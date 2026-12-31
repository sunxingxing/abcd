// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_installation.h"
#include "literal_plan.h"
#include "evaluation_input_scope.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

#include "../analysis/value_flow.h"
#include "../analysis/value_edits.h"
#include "evaluation_aliases.h"
#include "evaluation_liveness.h"
#include "evaluation_plan.h"
#include "private_literal_steps.h"
#include "expression_observation.h"
#include "phase_corridor.h"
#include "effect_order.h"
#include "hole_protocol.h"
#include "abcd/analysis/dominators.h"

namespace abcd::source {
namespace {
using Error = LiteralError;
using Guards = std::span<const std::optional<analysis::OpId>>;
void Require(bool condition, Error error) { if (!condition) throw error; }
// A buffered array literal's dense constant prefix; zero for a fresh empty
// array or when no count was supplied (the cursor then fails closed).
std::uint64_t BufferPrefix(std::span<const std::optional<std::uint32_t>> buffers, analysis::OpId allocation,
    const analysis::ValueProgram& graph) {
  const auto* array = std::get_if<analysis::ValueArrayAllocation>(&graph.ops[allocation.value].operation);
  if (!array || !array->literal || allocation.value >= buffers.size() || !buffers[allocation.value]) return 0;
  return *buffers[allocation.value];
}
// This conditional proof is discharged by the family receiver projection, not
// inferred from a Language operand here. Index it once for both use and interval
// censuses; an uninitialized/repeated-super check never becomes a literal elision.
std::vector<std::uint8_t> InitializedReceiverChecks(const analysis::ValueProgram& graph,
    std::span<const analysis::OpId> guards, const EvaluationPlan* evaluation) {
  std::vector<std::uint8_t> initialized;
  // Phased planning has already validated the guard identities, but has
  // not assigned operation placements yet. Replay uses the same identities.
  if (evaluation) {
    Require(guards.empty(), Error::kReceiver);
    guards = evaluation->receiver_guards;
  }
  if (guards.empty()) return initialized;
  Require(evaluation || graph.phases.empty(), Error::kReceiver);
  initialized.resize(graph.ops.size());
  for (std::size_t i = 0; i < guards.size(); ++i) {
    const auto id = guards[i];
    Require((i == 0 || guards[i - 1] < id) && id.value < graph.ops.size(), Error::kReceiver);
    const auto& op = graph.ops[id.value];
    const auto* check = std::get_if<analysis::ValueSuperCheck>(&op.operation);
    Require(check && op.life == analysis::ValueLife::kLive && !op.result && op.use_count == 1 &&
        op.first_use.value < graph.uses.size(), Error::kReceiver);
    const auto& use = graph.uses[op.first_use.value];
    Require(use.life == analysis::ValueLife::kLive && use.owner == decltype(use.owner){id} &&
        use.role == analysis::OperandRole::kGuardValue && use.purpose == analysis::ReadPurpose::kProtocol,
        Error::kReceiver);
    switch (check->kind) {
      case analysis::SuperCheckKind::kRequireInitialized: initialized[id.value] = 1; break;
      case analysis::SuperCheckKind::kNoop:
      case analysis::SuperCheckKind::kRequireUninitialized: break;
    }
  }
  return initialized;
}
analysis::MethodOrder Flow(const analysis::ValueProgram& graph, const EvaluationPlan* evaluation, const CellEvaluation* cells) {
  if (evaluation) {
    Require(evaluation->flow == EvaluationFlow::kPhased && !graph.phases.empty() &&
        evaluation->operations.size() == graph.ops.size(), Error::kFlow);
  } else {
    Require(graph.phases.empty(), Error::kFlow);
  }
  auto proof = analysis::VerifyMethodOrder(graph);
  if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&proof)) {
    if (*error == analysis::ValueAvailabilityError::kResourceLimit) throw Error::kResourceLimit;
    if (*error == analysis::ValueAvailabilityError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kFlow;
  }
  auto& order = std::get<analysis::MethodOrder>(proof);
  if (evaluation) {
    const auto& dominators = order.Tree();
    // Guard omission requires a fresh completed-store/owner witness, not merely
    // a caller-supplied placement. Keep catch edges and original PC identities.
    std::optional<VerifiedCellEvaluation> verified_cells;
    if (evaluation->cells) {
      const auto cells = VerifiedCellEvaluation::Check(graph, *evaluation->cells);
      if (const auto* error = std::get_if<CellEvaluationError>(&cells)) {
        if (*error == CellEvaluationError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == CellEvaluationError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kFlow;
      }
      verified_cells = std::get<VerifiedCellEvaluation>(cells);
    }
    const auto aliases = VerifyEvaluationAliases(graph, *evaluation, &dominators,
        nullptr, verified_cells ? &*verified_cells : nullptr);
    if (const auto* error = std::get_if<EvaluationFailure>(&aliases)) {
      if (*error == EvaluationError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kFlow;
    }
    const auto elided = VerifyElidedPureEvaluations(graph, *evaluation);
    if (const auto* error = std::get_if<EvaluationFailure>(&elided)) {
      if (*error == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kFlow;
    }
    return std::move(order);
  }
  if (cells) {
    const auto checked = VerifyCellEvaluation(graph, *cells);
    if (const auto* error = std::get_if<CellEvaluationError>(&checked)) {
      if (*error == CellEvaluationError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == CellEvaluationError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kFlow;
    }
  }
  return std::move(order);
}
struct LiteralPosition { std::optional<analysis::WorkBlockId> head; std::size_t order = 0; };
class LiteralPath {
 public:
  const analysis::DominatorTree& Dominators() const { return dominators_; }
  bool ReceiverField(const analysis::ValueOp& op) const {
    return (contract_ == SourceContract::kLanguageSourceV10 &&
        DynamicInstallation(graph_, op) != MemberInstallation::kNone) || IsReceiverField(graph_, op, (evaluation_ ? *evaluation_ : normal_aliases_).aliases);
  }
  LiteralPath(const analysis::ValueProgram& graph, const EvaluationPlan* evaluation,
      const analysis::DominatorTree& dominators, const CellEvaluation* cells, SourceContract contract)
      : contract_(contract), graph_(graph), evaluation_(evaluation),
        cells_(evaluation ? (evaluation->cells ? &*evaluation->cells : nullptr) : cells),
        dominators_(dominators) {
    if (!evaluation) {
      normal_aliases_.operations.resize(graph.ops.size());
      const auto aliases = BuildEvaluationAliases(graph, normal_aliases_, cells);
      if (const auto* error = std::get_if<EvaluationFailure>(&aliases)) {
        if (*error == EvaluationError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kFlow;
      }
    }
    auto effects = BuildEffectOrder(graph);
    if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&effects)) {
      if (*error == analysis::ValueAvailabilityError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == analysis::ValueAvailabilityError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kFlow;
    }
    effects_ = std::get<EffectOrder>(std::move(effects));
    // Native initialization with already available RHSs is an all-path
    // effect chain. Forward must-reach and exact predecessor identities prove
    // each write executes once per allocation, including arbitrary pure CFG
    // splits/joins. Counts only bound this walk; they do not prove identity.
    std::vector<std::optional<analysis::OpId>> owners;
    std::vector<std::uint32_t> count;
    owners.resize(graph.ops.size()); count.resize(graph.ops.size());
    flat_.resize(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
      computed_names_ |= op.life == analysis::ValueLife::kLive && computed &&
          computed->name_setting == analysis::PropertyNameSetting::kPropertyKey;
      if (op.life != analysis::ValueLife::kLive || op.use_count != (computed ? 3U : 2U) ||
          !IsLiteralDefinition(op.operation)) continue;
      const auto base = Resolve(graph.uses[op.first_use.value].operand);
      const auto* value = std::get_if<analysis::ValueId>(&base);
      const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
      if (!result || !AggregateAllocation(graph.ops[result->op.value].operation)) continue;
      owners[i] = result->op; ++count[result->op.value];
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (!count[i]) continue;
      const auto& allocation = graph.ops[i];
      analysis::OpId previous{static_cast<std::uint32_t>(i)};
      bool native = true;
      for (std::uint32_t n = 0; n < count[i]; ++n) {
        const auto next = effects_->after[previous.value];
        if (!next || owners[next->value] != analysis::OpId{static_cast<std::uint32_t>(i)} ||
            effects_->before[next->value] != EffectPredecessor{previous}) { native = false; break; }
        const auto& write = graph.ops[next->value];
        const auto rhs = Resolve(graph.uses[write.first_use.value+1].operand);
        if (const auto* value = std::get_if<analysis::ValueId>(&rhs))
          if (!graph.values[value->value].domain.IsLanguage() || !Available(*value, allocation)) {
            native = false; break;
          }
        previous = *next;
      }
      flat_[i] = native;
    }
    if (!evaluation) return;
    std::vector<std::size_t> incoming;
    std::vector<std::optional<analysis::WorkBlockId>> next;
    std::vector<std::uint8_t> previous;
    incoming.resize(graph.blocks.size()); next.resize(graph.blocks.size());
    previous.resize(graph.blocks.size()); positions_.resize(graph.blocks.size());
    for (const auto& edge : graph.edges) { ++incoming[edge.target.value]; }
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      const auto& block = graph.blocks[b];
      std::optional<analysis::EdgeId> normal;
      std::size_t count = 0;
      for (std::size_t e = block.first_edge.value; e < std::size_t(block.first_edge.value) + block.edge_count; ++e) {
        if (graph.edges[e].kind == analysis::FlowEdgeKind::kException) continue;
        ++count; normal = analysis::EdgeId{static_cast<std::uint32_t>(e)};
      }
      if (count != 1 || graph.phases[b].phase == analysis::ExceptionPhase::kCatch) continue;
      const auto& edge = graph.edges[normal->value];
      if (edge.kind != analysis::FlowEdgeKind::kFallthrough || incoming[edge.target.value] != 1 ||
          graph.phases[edge.target.value].phase == analysis::ExceptionPhase::kCatch) continue;
      next[b] = edge.target; previous[edge.target.value] = 1;
    }
    for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
      if (previous[root]) continue;
      std::size_t b = root, order = 0;
      for (;;) {
        Require(!positions_[b].head, Error::kFlow);
        positions_[b] = {analysis::WorkBlockId{static_cast<std::uint32_t>(root)}, order++};
        if (!next[b]) break;
        b = next[b]->value;
      }
    }
  }
  analysis::ValueOperand Resolve(const analysis::ValueOperand& operand) const {
    return ResolveEvaluationOperand(evaluation_ ? *evaluation_ : normal_aliases_, operand);
  }
  bool Available(analysis::ValueId value, const analysis::ValueOp& site) const {
    return analysis::ValueAvailableAt(graph_, dominators_, value, site.block, site.order);
  }
  bool Same(analysis::WorkBlockId a, analysis::WorkBlockId b) const {
    if (!evaluation_) return a == b;
    return positions_[a.value].head && positions_[a.value].head == positions_[b.value].head;
  }
  bool Before(const analysis::ValueOp& a, const analysis::ValueOp& b) const {
    return effects_.Before(graph_, Id(a), b.block, b.order);
  }
  bool Alias(analysis::OpId id) const {
    return (evaluation_ ? *evaluation_ : normal_aliases_).operations[id.value].kind == EvaluationKind::kAlias;
  }
  bool IdentityPhi(const analysis::OperandUse& use) const {
    return IsIdentityPhiInput(evaluation_ ? *evaluation_ : normal_aliases_, use);
  }
  std::uint32_t Position(analysis::OpId id) const { return effects_->position[id.value]; }
  bool ComputedNames() const { return computed_names_; }
  bool MustFollow(analysis::OpId before, analysis::OpId after) const {
    // Both directions must agree at every step. An initialized cell guard
    // can occupy an event in the original graph but has no source effect.
    // These mutually unique links give each skipped guard one predecessor.
    while (const auto next = effects_->after[before.value]) {
      if (effects_->before[next->value] != EffectPredecessor{before}) return false;
      if (*next == after) return true;
      if (!InitializedGuard(*next)) return false;
      before = *next;
    }
    return false;
  }
  bool NativeBefore(analysis::OpId allocation, const analysis::ValueOp& write) const {
    // Candidate only. VerifyNesting independently proves the complete exact
    // must-reach effect chain, including single execution and no early exit.
    if (computed_names_ && !evaluation_) return Before(graph_.ops[allocation.value], write);
    if (flat_[allocation.value]) return Before(graph_.ops[allocation.value], write);
    if (evaluation_) {
      const auto& origin = graph_.ops[allocation.value];
      return Same(origin.block, write.block) &&
          (origin.block == write.block ? origin.order < write.order :
           positions_[origin.block.value].order < positions_[write.block.value].order);
    }
    // Late owned expression trees retain the existing local native interval.
    // This is a representation gap; never add a layout condition after the
    // common available-RHS/all-path proof has discharged initialization.
    return graph_.ops[allocation.value].block == write.block && Before(graph_.ops[allocation.value], write);
  }
  bool Elided(analysis::OpId id) const {
    return evaluation_ && evaluation_->operations[id.value].kind == EvaluationKind::kElidedPure;
  }
  bool InitializedGuard(analysis::OpId id) const {
    return cells_ && IsInitializedCellGuard(graph_, *cells_, id);
  }
  std::optional<analysis::OpId> GuardPeer(Guards modules, analysis::OpId id) const {
    if (evaluation_)
      if (const auto peer = GuardedPeer(*evaluation_, id)) return peer;
    return id.value < modules.size() ? modules[id.value] : std::nullopt;
  }
  bool Phased() const { return evaluation_ != nullptr; }
  bool After(const analysis::ValueOp& last, const analysis::OperandUse& use) const {
    if (const auto* id = std::get_if<analysis::OpId>(&use.owner)) return Before(last, graph_.ops[id->value]);
    if (!use.incoming) return false;
    const auto* edge = std::get_if<analysis::EdgeId>(&*use.incoming);
    if (!edge) return false;
    const auto& flow = graph_.edges[edge->value];
    if (flow.kind == analysis::FlowEdgeKind::kException) {
      // The handler sees the value at Before, so the final write's Commit
      // must precede the actual throwing operation on the full graph.
      if (!evaluation_) return false;
      const auto& phase = graph_.phases[flow.source.value];
      return phase.phase == analysis::ExceptionPhase::kBefore && phase.operation &&
          Before(last, graph_.ops[phase.operation->value]);
    }
    return effects_.Before(graph_, Id(last), flow.source, graph_.blocks[flow.source.value].op_count);
  }
 private:
  analysis::OpId Id(const analysis::ValueOp& op) const {
    return {graph_.blocks[op.block.value].first_op.value + op.order};
  }
  static bool AggregateAllocation(const analysis::ValueOperation& operation) {
    return std::holds_alternative<analysis::ValueObjectAllocation>(operation) ||
        std::holds_alternative<analysis::ValueArrayAllocation>(operation);
  }
  SourceContract contract_;
  const analysis::ValueProgram& graph_;
  const EvaluationPlan* evaluation_;
  const CellEvaluation* cells_;
  const analysis::DominatorTree& dominators_;
  std::vector<LiteralPosition> positions_;
  EvaluationPlan normal_aliases_;
  EffectOrder effects_;
  std::vector<std::uint8_t> flat_;
  bool computed_names_ = false;
};
analysis::OpId Allocation(const analysis::ValueProgram& graph, analysis::OpId id, const LiteralPath& path, bool same_path, EvaluationInputSite* failure) {
  EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralAllocation, id});
  Require(id.value < graph.ops.size(), Error::kDefinition);
  const auto& op = graph.ops[id.value];
  const auto* write = std::get_if<analysis::ValueOwnWrite>(&op.operation);
  const bool spread=std::holds_alternative<analysis::ValueCopyProperties>(op.operation);
  const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
  const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&op.operation);
  Require(op.life == analysis::ValueLife::kLive && (write || indexed || spread || computed) && (spread == op.result.has_value()) && op.use_count == (computed ? 3 : 2),
      Error::kDefinition);
  if (indexed) Require(indexed->kind == analysis::IndexedDefinition::kOwnStore ||
      indexed->kind == analysis::IndexedDefinition::kDefineField, Error::kDefinition);
  Require(spread || indexed || computed || write->kind == analysis::OwnWriteKind::kStore ||
      write->kind == analysis::OwnWriteKind::kDefineField, Error::kDefinition);
  const auto& base = graph.uses[op.first_use.value];
  const auto& stored = graph.uses[op.first_use.value + (computed ? 2 : 1)];
  if (computed) Require(graph.uses[op.first_use.value+1].role == analysis::OperandRole::kKey, Error::kDefinition);
  Require(base.role == analysis::OperandRole::kBase && stored.role == analysis::OperandRole::kStoredValue &&
      base.purpose == analysis::ReadPurpose::kOperand && stored.purpose == analysis::ReadPurpose::kOperand,
      Error::kDefinition);
  const auto operand = path.Resolve(base.operand);
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  Require(value && value->value < graph.values.size(), Error::kReceiver);
  const auto& definition = graph.values[value->value];
  Require(definition.domain.IsLanguage(), Error::kDomain);
  const auto* result = std::get_if<analysis::OpResult>(&definition.origin);
  Require(result && result->op.value < graph.ops.size(), Error::kReceiver);
  const auto& allocation = graph.ops[result->op.value];
  // A buffered object can use STOWNBYINDEX for numeric property names.
  // Only an array receiver gives these indices array cursor semantics.
  const auto* object = std::get_if<analysis::ValueObjectAllocation>(&allocation.operation);
  const bool own_index = indexed && indexed->kind == analysis::IndexedDefinition::kOwnStore;
  Require(allocation.life == analysis::ValueLife::kLive &&
      ((object && (!own_index || object->literal)) ||
       (own_index && std::holds_alternative<analysis::ValueArrayAllocation>(allocation.operation))) &&
      allocation.result == *value && allocation.use_count == 0 &&
      (!same_path || path.Before(allocation, op)), Error::kReceiver);
  return result->op;
}
void RepeatImmediate(LiteralPlan& plan, analysis::OpId producer) {
  if (plan.repeated_immediates.empty()) plan.repeated_immediates.resize(plan.nested.size());
  plan.repeated_immediates[producer.value] = 1;
  plan.nested[producer.value].reset();
}

struct LiteralStaging {
  bool reached_verification = false;
  void Preserve(analysis::OpId allocation, std::size_t operations) {
    if (allocations.empty()) allocations.resize(operations);
    allocations[allocation.value] = 1;
  }

  // Moving a nested allocation's writes out of the expression also moves its
  // enclosing initializers out. Owners precede their nested producers, so a
  // single reverse pass closes requests, including shared ancestors.
  void Close(std::span<const std::optional<analysis::OpId>> owners) {
    for (std::size_t i = owners.size(); i-- > 0;) {
      if (allocations[i] && owners[i]) allocations[owners[i]->value] = 1;
    }
  }

  std::vector<std::uint8_t> allocations;
};

void NestUse(const analysis::ValueProgram& graph, LiteralPlan& plan,
    analysis::OpId producer, analysis::UseId use,
    std::span<const std::optional<analysis::OpId>> owners, LiteralStaging* staging) {
  if (!plan.repeated_immediates.empty() && plan.repeated_immediates[producer.value]) return;
  const auto& occurrence = graph.uses[use.value];
  if (occurrence.role == analysis::OperandRole::kReceiver) {
    const auto* call = std::get_if<analysis::OpId>(&occurrence.owner);
    const auto* invoke = call ? std::get_if<analysis::ValueInvoke>(&graph.ops[call->value].operation) : nullptr;
    if (invoke && invoke->form == analysis::CallArgumentForm::kApplyArray &&
        ImmediateCopyOperand(graph, producer) == analysis::ValueOperand{analysis::SpecialValue::kUndefined}) {
      // A plain spread call supplies undefined implicitly. Preserve the
      // checked immediate rather than owning an operand with no source site.
      RepeatImmediate(plan, producer);
      return;
    }
  }
  auto& previous = plan.nested[producer.value];
  if (!previous) {
    previous = use;
    return;
  }
  // The same primitive has no reference identity, evaluation effect, or
  // catch state. Keep both use occurrences instead of assigning them one
  // expression node. All other computations retain single syntax ownership.
  if (ImmediateCopyOperand(graph, producer)) {
    RepeatImmediate(plan, producer);
    return;
  }
  Require(staging != nullptr, Error::kObserved);
  for (const auto occurrence : {*previous, use}) {
    const auto parent = std::get<analysis::OpId>(graph.uses[occurrence.value].owner);
    Require(owners[parent.value].has_value(), Error::kDefinition);
    staging->Preserve(*owners[parent.value], graph.ops.size());
  }
}

void EarlyValue(const analysis::ValueProgram& graph, const LiteralPlan& plan, const analysis::ValueOp& allocation,
    const analysis::ValueOperand& original, const LiteralPath& path, analysis::OpId owner, analysis::UseId use, EvaluationInputSite* failure) {
  EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralRhsAvailability, owner, use, std::get_if<analysis::ValueId>(&original) ? std::optional{std::get<analysis::ValueId>(original)} : std::nullopt});
  const auto operand = path.Resolve(original);
  if (RepeatedLiteralOperand(graph, &plan, operand)) return;
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  if (!value) return;
  const auto& definition = graph.values[value->value];
  Require(definition.domain.IsLanguage(), Error::kDomain);
  // The fresh common SSA proof owns availability at the actual allocation,
  // including successful Commit and dominating phi/catch entry. A native
  // initializer's all-path effect chain or local/phase interval cannot reenter
  // a dominating phi block and overwrite its source edge-copy storage.
  // Do not replace this proof with producer/block identity matching.
  Require(path.Available(*value, allocation), Error::kLateValue);
}
std::uint32_t StoredOrdinal(const analysis::ValueOp& op) {
  return std::holds_alternative<analysis::ValueComputedOwnWrite>(op.operation) ? 2 : 1;
}
bool NamesValue(const analysis::ValueOp& op) {
  if (const auto* own = std::get_if<analysis::ValueOwnWrite>(&op.operation))
    return own->name_setting == analysis::PropertyNameSetting::kPropertyKey;
  if (const auto* own = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation))
    return own->name_setting == analysis::PropertyNameSetting::kPropertyKey;
  return false;
}
bool Aggregate(const analysis::ValueOperation& op) {
  return std::holds_alternative<analysis::ValueArrayAllocation>(op) ||
      std::holds_alternative<analysis::ValueObjectAllocation>(op);
}
bool AbsentHeritage(const analysis::ValueProgram& graph, const analysis::ValueOp& op,
    const analysis::ValueOperand& operand) {
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  return std::holds_alternative<analysis::ValueClassCreation>(op.operation) && value &&
      graph.values[value->value].domain == analysis::ValueKinds::Hole();
}
bool LiteralExpression(const analysis::ValueProgram& graph, const analysis::ValueOp& op, std::size_t index, Guards guards, SourceContract contract, bool property_initializer = false) {
  const auto* global=std::get_if<analysis::ValueGlobalRead>(&op.operation);
  if(global && global->lookup==analysis::GlobalLookup::kVar && !GlobalScripts(contract))return false;
  const auto shape = DescribeEvaluation(op.operation);
  if (!shape || !shape->expression || shape->Count() != op.use_count ||
      (shape->inputs != InputEvaluation::kEager && !(property_initializer && shape->inputs == InputEvaluation::kClassHeritage)) || !op.result ||
      !graph.values[op.result->value].domain.IsLanguage()) return false;
  switch (shape->source) {
    case SourceEvaluation::kPure:
      if (!analysis::CanErasePureOp(op)) return false;
      break;
    // Normalized suspension already has a native expression and owned resume
    // protocol. Literal nesting must still prove its unique use, effect order,
    // catch snapshots and original lexical scope; it cannot move the suspension.
    case SourceEvaluation::kDirect: case SourceEvaluation::kSnapshotInputs:
    case SourceEvaluation::kSuspending: break;
    case SourceEvaluation::kInvocation:
    case SourceEvaluation::kUnsupported: return false;
  }
  // Expression capability never discharges module TDZ, single ownership,
  // capture environment, escape, effect/catch order or repeated-input reads.
  // IndexModuleEvaluations validates the complete live-read census, including
  // initialized local and namespace reads that have no separate TDZ guard.
  // A populated checked index admits those reads too; paired guards, when
  // present, remain events owned by the interval/use proofs below.
  return !std::holds_alternative<analysis::ValueModuleRead>(op.operation) ||
      index < guards.size();
}
// A native member call consumes its base through the callee Reference. The
// duplicate wire receiver is not a second evaluation. Recognize only the exact
// SSA base/property pair; CallPlan independently checks the source binding.
bool ReferenceReceiver(const analysis::ValueProgram& graph, analysis::UseId use, const LiteralPath& path) {
  const auto& occurrence = graph.uses[use.value];
  const auto* owner = std::get_if<analysis::OpId>(&occurrence.owner);
  if (!owner || owner->value >= graph.ops.size()) return false;
  const auto& call = graph.ops[owner->value];
  const auto* invoke = std::get_if<analysis::ValueInvoke>(&call.operation);
  if (!invoke || invoke->receiver != analysis::InvokeReceiver::kExplicit ||
      call.use_count < 2 || use.value != call.first_use.value + 1) return false;
  const auto callee_operand = path.Resolve(graph.uses[call.first_use.value].operand);
  const auto* callee = std::get_if<analysis::ValueId>(&callee_operand);
  if (!callee) return false;
  const auto* result = std::get_if<analysis::OpResult>(&graph.values[callee->value].origin);
  if (!result) return false;
  const auto& property = graph.ops[result->op.value];
  if (!(std::holds_alternative<analysis::ValueNamedRead>(property.operation) ||
        std::holds_alternative<analysis::ValuePropertyRead>(property.operation)) || !property.use_count) return false;
  const auto base_operand = path.Resolve(graph.uses[property.first_use.value].operand);
  const auto receiver_operand = path.Resolve(occurrence.operand);
  const auto* base = std::get_if<analysis::ValueId>(&base_operand);
  const auto* receiver = std::get_if<analysis::ValueId>(&receiver_operand);
  return base && receiver && *base == *receiver && path.Before(property, call);
}
// Check laminar allocation/initialization intervals with one stack. Nested
// creation may execute in native literal syntax only when every intervening
// observable operation is an owned creation, definition, or single-use read
// expression. Subtrees stay within their property interval and preserve
// operand order. Name globals retain their actual read site and lexical
// destination; var/object-global lookups, catch snapshots and escapes refuse.
void VerifyNesting(const analysis::ValueProgram& graph, const LiteralPlan& plan,
    const std::vector<std::optional<analysis::OpId>>& owners, Guards guards, Guards projected,
    const LiteralPath& path, const EvaluationPlan* evaluation,
    std::span<const std::uint8_t> initialized_receivers, EvaluationInputSite* failure,
    SourceContract contract, LiteralStaging* staging, bool check_key_order,
    std::vector<std::uint8_t>& late_computed_keys) {
  if (plan.nested.empty()) return;
  Require(plan.nested.size() == graph.ops.size(), Error::kFlow);
  std::vector<std::optional<analysis::OpId>> ends;
  std::vector<analysis::OpId> stack;
  std::vector<std::size_t> first_read, last_write;
  first_read.resize(graph.ops.size()); last_write.resize(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) { first_read[i] = last_write[i] = i; }
  std::vector<std::optional<analysis::OpId>> value_owners;
  value_owners.resize(graph.ops.size());
  ends.resize(graph.ops.size()); stack.resize(graph.ops.size());
  std::vector<std::optional<analysis::OpId>> catch_sites;
  if (evaluation) catch_sites.resize(stack.size());
  std::optional<PhaseCorridors> phases;
  // This pass proves literal intervals; it needs catch indexing, not a second
  // interval index derived from a candidate EvaluationPlan::literals witness.
  if (evaluation) phases.emplace(graph, *evaluation, PhaseLiteralIntervals::kExclude);
  for (const auto& object : plan.objects) {
    if (object.form == LiteralForm::kStatements) continue;
    ends[object.allocation.value] = plan.definitions[object.first + object.count - 1];
  }
  const auto is_array = [&](analysis::OpId id) {
    return std::holds_alternative<analysis::ValueArrayAllocation>(
        graph.ops[id.value].operation);
  };
  // The array planner owns these writes and the exact operand replay between
  // them. Borrow its construction extent in the existing interval stack so
  // objects within that extent can retain their own field proofs.
  for (std::uint32_t i = 0; i < projected.size(); ++i) {
    if (const auto owner = projected[i]) {
      Require(owner->value < graph.ops.size(), Error::kDefinition);
      if (is_array(*owner)) ends[owner->value] = analysis::OpId{i};
    }
  }
  const auto projected_array = [&](analysis::OpId id) {
    return !projected.empty() && ends[id.value] && is_array(id) &&
        projected[ends[id.value]->value] == id;
  };
  for (std::size_t i = graph.ops.size(); i-- > 0;) {
    if (!plan.nested[i]) continue;
    EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralNesting, analysis::OpId{static_cast<std::uint32_t>(i)}, plan.nested[i]});
    Require(plan.nested[i]->value < graph.uses.size(), Error::kDefinition);
    const auto* parent = std::get_if<analysis::OpId>(&graph.uses[plan.nested[i]->value].owner);
    Require(parent && parent->value > i && parent->value < graph.ops.size() &&
        path.Before(graph.ops[i], graph.ops[parent->value]), Error::kDefinition);
    value_owners[i] = owners[parent->value] ? owners[parent->value] : value_owners[parent->value];
    Require(value_owners[i] && value_owners[i]->value < i, Error::kDefinition);
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!plan.nested[i]) continue;
    EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralNesting, analysis::OpId{static_cast<std::uint32_t>(i)}, plan.nested[i]});
    const auto& op = graph.ops[i]; const auto use = *plan.nested[i];
    const auto* naming_parent = std::get_if<analysis::OpId>(&graph.uses[use.value].owner);
    Require(op.life == analysis::ValueLife::kLive && (Aggregate(op.operation) || LiteralExpression(graph, op, i, guards, contract,
        naming_parent && IsLiteralDefinition(graph.ops[naming_parent->value].operation) &&
        use.value == graph.ops[naming_parent->value].first_use.value + StoredOrdinal(graph.ops[naming_parent->value]))) && op.result &&
        use.value < graph.uses.size(), Error::kDefinition);
    const auto& occurrence = graph.uses[use.value];
    const auto* parent = std::get_if<analysis::OpId>(&occurrence.owner);
    Require(parent && value_owners[i] && (owners[parent->value] || plan.nested[parent->value]) &&
        path.Resolve(occurrence.operand).index() == analysis::ValueOperand{*op.result}.index() &&
        std::get<analysis::ValueId>(path.Resolve(occurrence.operand)) == *op.result &&
        value_owners[i]->value < i && parent->value > i, Error::kDefinition);
  }
  // Aliases keep original use chains. One canonical census also sees every
  // indirect consumer and catch/phi observation, without walking aliases per
  // nested node or silently treating transport reads as unique ownership.
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    const auto& read = graph.uses[u];
    if (read.life != analysis::ValueLife::kLive) continue;
    const auto* user = std::get_if<analysis::OpId>(&read.owner);
    // Flow independently certified dead closure before this census. Its
    // original operands/PCs remain in the graph and later source anchors.
    if (user && ((!projected.empty() && projected[user->value] &&
        plan.nested[projected[user->value]->value]) || graph.ops[user->value].life != analysis::ValueLife::kLive || path.Alias(*user) || path.Elided(*user) || path.InitializedGuard(*user) ||
        (!initialized_receivers.empty() && initialized_receivers[user->value]))) continue;
    const auto operand = path.Resolve(read.operand);
    const auto* value = std::get_if<analysis::ValueId>(&operand);
    const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!result || !plan.nested[result->op.value]) continue;
    const auto i = result->op.value; const analysis::UseId at{static_cast<std::uint32_t>(u)};
    if (at == *plan.nested[i] ||
        (user && plan.nested[user->value] && ReferenceReceiver(graph, at, path)) ||
        (user && path.GuardPeer(guards, result->op) == *user) ||
        (user && owners[user->value] == result->op && at == graph.ops[user->value].first_use)) continue;
    // A real observation outside the expression defeats unique ownership.
    // Initialized guards and duplicate receiver operands have already been
    // discharged. Preserve source sites only for the remaining observations.
    if (!staging) {
      EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralUse,
                                          user ? std::optional{*user} : std::nullopt, at, *value});
      throw Error::kObserved;
    }
    staging->Preserve(*value_owners[i], graph.ops.size());
  }
  // Observations, operand order and independent effects can each require
  // staging in different initializers. Collect their requests against this
  // same ownership graph before closing the set and rebuilding once.
  // Only needed when a computed definition would move a possible coercion
  // ahead of an inlined RHS. Prove its entire operand tree in the existing
  // postorder visit. External operands are available snapshots checked below.
  std::vector<std::uint8_t> inert;
  if (check_key_order) inert.resize(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!plan.nested[i] || Aggregate(graph.ops[i].operation)) continue;
    const auto& op = graph.ops[i];
    if (!inert.empty()) inert[i] = analysis::CanErasePureOp(op);
    const auto shape = DescribeEvaluation(op.operation);
    Require(shape.has_value(), Error::kDefinition);
    std::optional<std::size_t> previous;
    for (std::uint32_t u = 0; u < op.use_count; ++u) {
      const analysis::UseId use{op.first_use.value + u};
      Require(!CheckEvaluationUse(graph, graph.uses[use.value], *shape, u), Error::kDefinition);
      if (ReferenceReceiver(graph, use, path)) continue;
      const auto operand = path.Resolve(graph.uses[use.value].operand);
      if (AbsentHeritage(graph, op, operand)) continue;
      if (RepeatedLiteralOperand(graph, &plan, operand)) continue;
      const auto* value = std::get_if<analysis::ValueId>(&operand);
      const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
      if (!result) continue;
      if (plan.nested[result->op.value] == use) {
        Require(!PredicateSnapshot(graph, op, operand), Error::kLateValue);
        // An aggregate operand occupies its entire initialization interval,
        // not just its allocation site. Arguments must be complete, disjoint
        // and in source operand order before their consuming expression.
        const auto finish = ends[result->op.value] ? ends[result->op.value]->value : result->op.value;
        Require(finish < i && value_owners[result->op.value] == value_owners[i], Error::kDefinition);
        if (previous && *previous >= first_read[result->op.value]) {
          // The operand interval would change order inside a native literal.
          // Keep the original operations and let the independent staged
          // storage and expression verifiers check their publication.
          EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralNesting,
              analysis::OpId{static_cast<std::uint32_t>(i)}, use, *value});
          Require(staging != nullptr, Error::kObserved);
          staging->Preserve(*value_owners[i], graph.ops.size());
        }
        first_read[i] = std::min(first_read[i], first_read[result->op.value]);
        previous = finish;
        if (!inert.empty()) inert[i] &= inert[result->op.value];
      } else Require(result->op.value < value_owners[i]->value, Error::kLateValue);
    }
  }
  bool class_heritage = false;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    class_heritage |= plan.nested[i] &&
        std::holds_alternative<analysis::ValueClassCreation>(graph.ops[i].operation);
  }
  if (class_heritage) {
    auto checked = AnalyzeHoleProtocol(graph);
    if (const auto* error = std::get_if<HoleProtocolError>(&checked)) {
      if (*error == HoleProtocolError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == HoleProtocolError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kNameSettingProof;
    }
    const auto& proof = std::get<HoleProtocol>(checked);
  }
  std::size_t depth = 0;
  std::optional<analysis::OpId> previous_effect;
  const auto observe_throw = [&](std::size_t frame, analysis::OpId site) {
    auto& first = catch_sites[frame];
    if (!first) {
      first = site;
      return;
    }
    if (phases->SameCatch(*first, site)) return;
    // An initializer needs its own uniform snapshot even after an enclosing
    // object is staged. Close() propagates requests to its enclosing owners.
    EvaluationInputScope input(failure, {EvaluationInputCheck::kLiteralNesting, site});
    Require(staging != nullptr, Error::kObserved);
    staging->Preserve(stack[frame], graph.ops.size());
  };
  const auto require_early = [&](analysis::OpId producer) {
    if (producer.value < stack[0].value) return;
    // A shared read may precede the inner literal but follow an enclosing
    // allocation. Keep that enclosing construction at its original sites.
    // Close propagates to its ancestors. The fresh plan must independently
    // prove availability at the remaining inner allocation.
    Require(staging && producer.value < stack[depth - 1].value, Error::kLateValue);
    const auto active = std::span(stack).first(depth);
    const auto after = std::upper_bound(active.begin(), active.end(), producer);
    const auto enclosing = *(after - 1);
    Require(!projected_array(enclosing), Error::kLateValue);
    staging->Preserve(enclosing, graph.ops.size());
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (depth && !(path.ComputedNames() && !path.Phased()))
      Require(path.Same(graph.ops[stack[0].value].block, op.block), Error::kFlow);
    const analysis::OpId id{static_cast<std::uint32_t>(i)};
    const bool in_array = depth && projected_array(stack[depth - 1]);
    const bool array = projected_array(id);
    const bool own_member = depth && !projected.empty() &&
        projected[i] == stack[depth - 1] &&
        std::holds_alternative<analysis::ValueObjectAllocation>(
            graph.ops[stack[depth - 1].value].operation);
    if (op.life != analysis::ValueLife::kLive || path.Alias(id) || path.InitializedGuard(id)) continue;
    if (path.ComputedNames() && !path.Phased() && HasOrderedEffect(op)) {
      if (depth) Require(previous_effect && path.MustFollow(*previous_effect, id), Error::kFlow);
      previous_effect = id;
    }
    // Check the original effect chain before suppressing projected syntax.
    // A verified prototype read can separate a class from its property store.
    if (!own_member && !projected.empty() && projected[i] && plan.nested[projected[i]->value] &&
        !projected_array(*projected[i])) continue;
    // Every effect folded into native aggregate syntax retains the outer
    // allocation's dispatch and staged catch values, not merely a normal path.
    // Comparing each site's copy bundle once is bounded by original copy volume.
    // Nonthrowing allocations still retain ordered creation/identity, but
    // cannot change a catch snapshot and have no exceptional exit to compare.
    // A paired read reserves its whole evaluation, including the guard's
    // exception and catch snapshot. Its operand use does not create a second
    // value observation or a separate source root.
    const auto guard_read = path.GuardPeer(guards, {static_cast<std::uint32_t>(i)});
    const bool nested_guard = guard_read &&
        std::holds_alternative<analysis::ValueGuard>(op.operation) && plan.nested[guard_read->value];
    const bool aggregate = Aggregate(op.operation) && (plan.nested[i] || (ends[i] && (!array || in_array)));
    // An allocation's own throw belongs to the child frame if it opens one.
    // Its parent consumes the child's checked snapshot when the frame closes.
    if (depth && phases && !(aggregate && ends[i]) &&
        (in_array || owners[i] || plan.nested[i] || nested_guard || own_member) &&
        OrderedEvaluation(op) && op.exceptional == analysis::ExceptionalCompletion::kMayThrow) {
      observe_throw(depth - 1, id);
    }
    if (aggregate) {
      if (depth) {
        if (!in_array) {
          Require(plan.nested[i].has_value(), Error::kObserved);
          Require(value_owners[i] == stack[depth - 1], Error::kDefinition);
        }
        if (ends[i] && (array || in_array))
          Require(path.Before(graph.ops[ends[i]->value], graph.ops[ends[stack[depth - 1].value]->value]),
              Error::kDefinition);
      } else {
        Require(!plan.nested[i], Error::kDefinition);
      }
      if (ends[i]) {
        if (phases) catch_sites[depth] =
            op.exceptional == analysis::ExceptionalCompletion::kMayThrow ? std::optional{id} : std::nullopt;
        stack[depth++] = id;
      }
    } else if (depth && !in_array) {
      if (owners[i]) {
        Require(owners[i] == stack[depth - 1], Error::kDefinition);
        std::size_t operand_end = last_write[stack[depth - 1].value];
        for (std::uint32_t ordinal = 1; ordinal < op.use_count; ++ordinal) {
          const analysis::UseId rhs{op.first_use.value + ordinal};
          if (ordinal == StoredOrdinal(op) && IsProjectedComputedObjectMethod(graph, projected, i)) continue;
          const auto operand = path.Resolve(graph.uses[rhs.value].operand);
          if (RepeatedLiteralOperand(graph, &plan, operand)) continue;
          const auto* value = std::get_if<analysis::ValueId>(&operand);
          const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
          if (!result) continue;
          if (plan.nested[result->op.value] != rhs)
            require_early(result->op);
          else {
            if (!inert.empty() && ordinal == StoredOrdinal(op)) {
              const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
              if (computed && IsComputedDataDefinition(op.operation) &&
                  !inert[result->op.value] && !CoercionPrimitive(graph,
                    path.Resolve(graph.uses[op.first_use.value + 1].operand))) {
                if (late_computed_keys.empty()) late_computed_keys.resize(graph.ops.size());
                late_computed_keys[i] = 1;
              }
            }
            if (first_read[result->op.value] <= operand_end) {
              // A later field can depend on a value computed before an
              // earlier commit. Keep the original writes in place and
              // recheck storage, rather than moving that read past the write.
              Require(staging != nullptr, Error::kDefinition);
              staging->Preserve(stack[depth - 1], graph.ops.size());
            }
            operand_end = ends[result->op.value] ? ends[result->op.value]->value : result->op.value;
          }
        }
        last_write[stack[depth - 1].value] = i;
      } else if (plan.nested[i]) {
        Require(value_owners[i] == stack[depth - 1], Error::kObserved);
        for (std::uint32_t p = 0; p < op.use_count; ++p) {
          const analysis::UseId use{op.first_use.value + p};
          if (ReferenceReceiver(graph, use, path)) continue;
          const auto operand = path.Resolve(graph.uses[use.value].operand);
          if (AbsentHeritage(graph, op, operand)) continue;
          if (RepeatedLiteralOperand(graph, &plan, operand)) continue;
          const auto* value = std::get_if<analysis::ValueId>(&operand);
          const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
          if (result && plan.nested[result->op.value] != use)
            require_early(result->op);
        }
      } else if (nested_guard) {
        Require(value_owners[guard_read->value] == stack[depth - 1], Error::kObserved);
      } else if (!own_member) {
        // An already projected member of the active object owns its effect
        // in this interval. It still participated in the order/catch checks.
        const bool initialized_receiver = !initialized_receivers.empty() && initialized_receivers[i];
        const bool heritage_hole = class_heritage && std::holds_alternative<analysis::ValueHole>(op.operation) &&
            op.normal == analysis::LanguageEffect::kNone && op.before_throw == analysis::LanguageEffect::kNone &&
            op.exceptional == analysis::ExceptionalCompletion::kImpossible;
        if (!initialized_receiver && !heritage_hole && !analysis::CanErasePureOp(op)) {
          // The event has its own execution site. Keep the surrounding
          // construction's stores there so evaluation order is preserved.
          EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralNesting,
              analysis::OpId{static_cast<std::uint32_t>(i)}});
          Require(staging != nullptr, Error::kObserved);
          staging->Preserve(stack[depth - 1], graph.ops.size());
        }
      }
    }
    if (depth && ends[stack[depth - 1].value] == id) {
      --depth;
      if (phases && depth && catch_sites[depth]) observe_throw(depth - 1, *catch_sites[depth]);
    }
  }
  Require(depth == 0, Error::kDefinition);
  if (staging && !staging->allocations.empty()) {
    staging->Close(value_owners);
    throw Error::kObserved;
  }
}
// Dominator subtrees isolate an unfinished activation: allocation subtree minus
// successful final Commit subtree. The feedback-edge census first checks this
// entire region. If a loop on a different path makes that proof too broad,
// check whether a loop can repeat a definition in the same activation.
// All edges participate, including exception dispatch. Shared O(V+E) work and
// storage, O(1) queries per literal; the use census independently forbids escape.
void VerifyStagedActivations(const analysis::ValueProgram& graph,
    const analysis::DominatorTree& dom,
    std::span<const std::optional<analysis::OpId>> finals,
    std::span<const std::optional<analysis::OpId>> allocations,
    std::span<const analysis::WorkBlockId> commits,
    EvaluationInputSite* failure) {
  const auto n = graph.blocks.size();
  Require(n <= std::numeric_limits<std::uint32_t>::max() - 2, Error::kResourceLimit);
  std::vector<std::uint8_t> color;
  std::vector<std::size_t> stack, next, sources, targets;
  color.resize(n); stack.resize(n); next.resize(n);
  sources.resize(n + 2); targets.resize(n + 2);
  bool natural_feedback = true;
  for (std::size_t root = 0; root < n; ++root) {
    if (color[root] || !dom.nodes[root].begin) continue;
    std::size_t depth = 1; stack[0] = root; next[0] = 0; color[root] = 1;
    while (depth) {
      const auto b = stack[depth - 1]; const auto& block = graph.blocks[b];
      if (next[depth - 1] == block.edge_count) { color[b] = 2; --depth; continue; }
      const auto target = graph.edges[block.first_edge.value + next[depth - 1]++].target.value;
      if (color[target] == 1) {
        ++sources[dom.nodes[b].begin]; ++targets[dom.nodes[target].begin];
        natural_feedback &= dom.Dominates({static_cast<std::uint32_t>(target)}, {static_cast<std::uint32_t>(b)});
      } else if (!color[target]) {
        color[target] = 1; stack[depth] = target; next[depth++] = 0;
      }
    }
  }
  for (std::size_t i = 1; i < sources.size(); ++i) {
    sources[i] += sources[i - 1]; targets[i] += targets[i - 1];
  }
  const auto census = [](const auto& index, const analysis::DominatorNode& node) {
    return index[node.end - 1] - index[node.begin - 1];
  };
  bool indexed_headers = false;
  const auto deepest_header = [&](analysis::WorkBlockId block) {
    if (!indexed_headers) {
      // The CFG walk has ended. Reuse its two arrays for dominator preorder
      // and the nearest dominating feedback target, stored as a preorder stamp.
      std::size_t reached = 0;
      for (std::size_t i = 0; i < n; ++i) {
        if (const auto stamp = dom.nodes[i].begin) {
          next[stamp - 1] = i;
          ++reached;
        }
      }
      for (std::size_t i = 0; i < reached; ++i) {
        const auto id = next[i];
        const auto& node = dom.nodes[id];
        if (targets[node.begin] != targets[node.begin - 1]) stack[id] = node.begin;
        else stack[id] = node.parent ? stack[node.parent->value] : 0;
      }
      indexed_headers = true;
    }
    return stack[block.value];
  };
  struct FeedbackSources {
    std::uint32_t first = std::numeric_limits<std::uint32_t>::max(), last = 0;
  };
  std::vector<FeedbackSources> reentry_sources;
  const auto reentry_after_commit = [&](analysis::WorkBlockId allocation,
      const analysis::DominatorNode& commit) {
    if (reentry_sources.empty()) {
      // All natural feedback sources to a header are in one dominator subtree
      // exactly when both extremes of their preorder stamps are in it.
      reentry_sources.resize(n);
      for (const auto& edge : graph.edges) {
        if (!dom.Dominates({edge.target.value}, {edge.source.value})) continue;
        const auto stamp = dom.nodes[edge.source.value].begin;
        auto& range = reentry_sources[edge.target.value];
        range.first = std::min(range.first, stamp);
        range.last = std::max(range.last, stamp);
      }
    }
    const auto& range = reentry_sources[allocation.value];
    return range.last && commit.begin <= range.first && range.last < commit.end;
  };
  for (std::size_t v = 0; v < finals.size(); ++v) {
    if (!finals[v]) continue;
    EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralStagedAcyclic, allocations[v]});
    const auto a = graph.ops[allocations[v]->value].block;
    const auto f = commits[finals[v]->value];
    const auto& an = dom.nodes[a.value]; const auto& fn = dom.nodes[f.value];
    Require(an.begin && fn.begin && dom.Dominates({a.value}, {f.value}), Error::kFlow);
    const auto allocation_targets = targets[an.begin] - targets[an.begin - 1];
    const auto before_final = graph.ops[finals[v]->value].block;
    const auto final_reentry = before_final == f && a != f ?
        targets[fn.begin] - targets[fn.begin - 1] : 0;
    if (census(sources, an) == census(sources, fn) &&
        census(targets, an) - census(targets, fn) + final_reentry == (a == f ? 0 : allocation_targets))
      continue;
    // A closed walk repeating a definition without revisiting its allocation
    // stays strictly below that allocation in the dominator tree. Its first
    // DFS ancestor is a feedback target. In a reducible flow that target
    // dominates the backedge source and therefore the repeated definition.
    // Earlier definition commits dominate the final definition, so one query
    // covers all writes. A new allocation at the same header still requires
    // completion of the earlier activation before every feedback edge to it.
    Require(natural_feedback && deepest_header(before_final) <= an.begin &&
        (!allocation_targets || reentry_after_commit(a, fn)), Error::kFlow);
  }
}
bool IsPrivateLiteralUse(const analysis::ValueProgram& graph, std::size_t use,
    analysis::OpId user, analysis::OpId allocation, Guards owners,
    Guards projected) {
  if (owners[user.value] == allocation && graph.ops[user.value].first_use.value == use)
    return true;
  return IsPrivateMemberReceiverUse(projected, user, allocation, graph.uses[use].role);
}
// Staged writes retain their CFG sites. The historical DAG proof is unchanged;
// cyclic methods additionally prove activation-local coverage before use checks.
void VerifyStaged(const analysis::ValueProgram& graph, const LiteralPlan& plan,
    Guards owners, Guards projected, const LiteralPath& path, EvaluationInputSite* failure) {
  if (plan.staged.empty()) return;
  std::vector<std::size_t> incoming, order, rank;
  incoming.resize(graph.blocks.size()); order.resize(graph.blocks.size()); rank.resize(graph.blocks.size());
  for (const auto& edge : graph.edges) {
    ++incoming[edge.target.value];
  }
  std::size_t count = 0;
  for (std::size_t b = 0; b < incoming.size(); ++b) { if (!incoming[b]) order[count++] = b; }
  for (std::size_t i = 0; i < count; ++i) {
    const auto b = order[i]; rank[b] = i;
    for (std::uint32_t e = 0; e < graph.blocks[b].edge_count; ++e) {
      const auto target = graph.edges[graph.blocks[b].first_edge.value + e].target.value;
      if (!--incoming[target]) order[count++] = target;
    }
  }
  const bool cyclic = count != graph.blocks.size();
  // Flow() proved the same complete Before/Commit/Catch topology.
  const auto& dom = path.Dominators();
  std::vector<analysis::WorkBlockId> commits;
  if (cyclic) {
    commits.resize(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i]; commits[i] = op.block;
      if (!path.Phased()) continue;
      const auto& before = graph.blocks[op.block.value];
      if (graph.phases[op.block.value].phase != analysis::ExceptionPhase::kBefore) continue;
      std::optional<analysis::WorkBlockId> commit;
      for (std::uint32_t e = 0; e < before.edge_count; ++e) {
        const auto& edge = graph.edges[before.first_edge.value + e];
        if (edge.kind == analysis::FlowEdgeKind::kException) continue;
        const auto& phase = graph.phases[edge.target.value];
        Require(!commit && phase.phase == analysis::ExceptionPhase::kCommit &&
            phase.operation == analysis::OpId{static_cast<std::uint32_t>(i)}, Error::kFlow);
        commit = edge.target;
      }
      if (commit) commits[i] = *commit;
    }
  }
  const auto precedes = [&](analysis::OpId a, analysis::OpId b) {
    const auto& first = graph.ops[a.value]; const auto& second = graph.ops[b.value];
    return dom.Dominates({commits[a.value].value}, {second.block.value}) &&
        (first.block != second.block || first.order < second.order);
  };
  std::vector<std::optional<analysis::OpId>> finals, allocations;
  finals.resize(graph.values.size()); allocations.resize(graph.values.size());
  for (const auto& object : plan.objects) {
    if (object.form != LiteralForm::kStatements) continue;
    EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralStagedStorage, object.allocation});
    const auto& allocation = graph.ops[object.allocation.value];
    const auto* buffer = std::get_if<analysis::ValueObjectAllocation>(&allocation.operation);
    const auto* array =
        std::get_if<analysis::ValueArrayAllocation>(&allocation.operation);
    Require((buffer && !object.indexed_first) ||
                (array && object.indexed_first),
            Error::kDefinition);
    auto last = object.allocation;
    for (std::uint32_t i = 0; i < object.count; ++i) {
      const auto id = plan.definitions[object.first + i]; const auto& op = graph.ops[id.value];
      const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&op.operation);
      // A split null-prototype literal can use ordinary assignment only
      // after the prototype setter committed. A catch or branch bypassing
      // that operation must not inherit the null-prototype assumption.
      if (i) {
        const auto& first = graph.ops[plan.definitions[object.first].value];
        const auto* copy = std::get_if<analysis::ValueCopyProperties>(&first.operation);
        if (buffer && !buffer->literal && copy && copy->kind == analysis::ObjectMutationKind::kSetPrototype &&
            first.use_count == 2 && IsNullPrototypeValue(graph, path.Resolve(graph.uses[first.first_use.value + 1].operand)))
          Require(path.Before(first, op), Error::kDefinition);
      }
      Require(
          object.indexed_first
              ? indexed != nullptr
              : (std::holds_alternative<analysis::ValueOwnWrite>(op.operation) ||
                 (indexed && (indexed->kind == analysis::IndexedDefinition::kDefineField ||
                              indexed->kind == analysis::IndexedDefinition::kOwnStore)) ||
                 IsComputedLiteralDefinition(op.operation) ||
                 std::holds_alternative<analysis::ValueCopyProperties>(op.operation)),
          Error::kDefinition);
      if (cyclic) {
        EvaluationInputScope order_site(failure, {EvaluationInputCheck::kLiteralOrder, id});
        Require(precedes(object.allocation, id), Error::kDefinition);
        if (precedes(last, id)) last = id;
        else Require(precedes(id, last), Error::kDefinition);
      } else if (rank[op.block.value] > rank[graph.ops[last.value].block.value] ||
          (op.block == graph.ops[last.value].block && op.order > graph.ops[last.value].order)) last = id;
    }
    finals[allocation.result->value] = last;
    allocations[allocation.result->value] = object.allocation;
  }
  if (cyclic) VerifyStagedActivations(graph, dom, finals, allocations, commits, failure);
  // Resolve each occurrence once. Copy aliases in phased IR must not hide an
  // early escape; conversely, a pure register copy is not an observation.
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
    if (use.life != analysis::ValueLife::kLive) continue;
    const auto operand = path.Resolve(use.operand);
    const auto* value = std::get_if<analysis::ValueId>(&operand);
    if (!value || !finals[value->value]) continue;
    const auto* user = std::get_if<analysis::OpId>(&use.owner);
    EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralStagedStorage,
        user ? std::optional{*user} : std::nullopt, analysis::UseId{static_cast<std::uint32_t>(i)}, *value});
    const auto& final = graph.ops[finals[value->value]->value];
    analysis::WorkBlockId block; std::size_t position;
    if (user) {
      const auto& op = graph.ops[user->value];
      if (op.life != analysis::ValueLife::kLive || path.Alias(*user) || path.Elided(*user)) continue;
      if (IsPrivateLiteralUse(graph, i, *user, *allocations[value->value], owners, projected)) continue;
      block = op.block; position = op.order;
    } else {
      Require(use.incoming && std::holds_alternative<analysis::EdgeId>(*use.incoming), Error::kObserved);
      const auto& edge = graph.edges[std::get<analysis::EdgeId>(*use.incoming).value];
      // An exceptional input is read at the throwing operation's Before
      // phase. The final write's successful Commit must already dominate it.
      block = edge.source; position = graph.blocks[block.value].op_count;
    }
    auto completed = final.block;
    if (path.Phased()) {
      const auto& before = graph.blocks[final.block.value];
      std::optional<analysis::WorkBlockId> commit;
      for (std::uint32_t e = 0; e < before.edge_count; ++e) {
        const auto& edge = graph.edges[before.first_edge.value + e];
        if (edge.kind == analysis::FlowEdgeKind::kException) continue;
        const auto& phase = graph.phases[edge.target.value];
        Require(!commit && phase.phase == analysis::ExceptionPhase::kCommit &&
            phase.operation == finals[value->value], Error::kFlow);
        commit = edge.target;
      }
      Require(commit.has_value(), Error::kFlow); completed = *commit;
    }
    Require(dom.Dominates({completed.value}, {block.value}) &&
        (final.block != block || final.order < position), Error::kObserved);
  }
}
struct FieldOwner { analysis::OpId allocation; analysis::OpId definition; };
// Accessors and own writes share the descriptor sequence. A later Set
// could call an accessor instead of defining a data property.
std::vector<bool> DescriptorObjects(const analysis::ValueProgram& graph, Guards projected) {
  std::vector<bool> objects;
  for (auto owner : projected) {
    if (!owner) continue;
    Require(owner->value < graph.ops.size(), Error::kDefinition);
    if (!std::holds_alternative<analysis::ValueObjectAllocation>(graph.ops[owner->value].operation)) continue;
    if (objects.empty()) objects.resize(graph.ops.size());
    objects[owner->value] = true;
  }
  return objects;
}
bool RequiresNativeDefinition(const analysis::ValueOperation& operation) {
  if (const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&operation))
    return indexed->kind == analysis::IndexedDefinition::kOwnStore;
  return std::holds_alternative<analysis::ValueCopyProperties>(operation) ||
      IsComputedLiteralDefinition(operation);
}
// A later selected field can force an earlier named definition into staged
// storage. A private function may still receive its name in the native
// aggregate: no observation separates creation and the store, and the
// function cannot escape through another operand. The complete construction
// must still replay all key reads, effects and original definitions.
bool PrivateComputedFunction(const analysis::ValueProgram& graph, const LiteralPath& path,
    const analysis::ValueOp& allocation, analysis::OpId id, SourceContract contract) {
  if (path.Phased() || !ComputedFunctionNames(contract)) return false;
  const auto& op = graph.ops[id.value];
  const auto* field = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
  if (!field || field->kind != analysis::OwnWriteKind::kStore || op.use_count != 3) return false;
  const auto& rhs = graph.uses[op.first_use.value + 2];
  if (rhs.life != analysis::ValueLife::kLive || rhs.owner != decltype(rhs.owner){id}) return false;
  const auto* value = std::get_if<analysis::ValueId>(&rhs.operand);
  if (!value || value->value >= graph.values.size()) return false;
  const auto& definition = graph.values[value->value];
  const auto* origin = std::get_if<analysis::OpResult>(&definition.origin);
  if (!origin || origin->op.value >= graph.ops.size()) return false;
  const auto& creation = graph.ops[origin->op.value];
  if (creation.life != analysis::ValueLife::kLive || creation.result != *value ||
      !std::holds_alternative<analysis::ValueFunctionCreation>(creation.operation) ||
      !LiteralExpression(graph, creation, origin->op.value, {}, contract) ||
      !path.Before(allocation, creation) || !path.MustFollow(origin->op, id)) return false;
  bool found = false;
  std::size_t visited = 0;
  for (auto ref = definition.first_use; ref; ref = graph.uses[ref->value].next) {
    if (ref->value >= graph.uses.size() || ++visited > graph.uses.size()) return false;
    const auto& use = graph.uses[ref->value];
    if (use.life != analysis::ValueLife::kLive) continue;
    if (found || &use != &rhs) return false;
    found = true;
  }
  return found;
}
std::variant<std::uint64_t, LiteralError> VerifyLiterals(
    const analysis::ValueProgram& graph, const LiteralPlan& plan, const EvaluationPlan* evaluation, Guards guards, Guards projected,
    std::span<const analysis::OpId> receiver_guards, const CellEvaluation* cells, EvaluationInputSite* failure,
    SourceContract contract, LiteralStaging* staging = nullptr,
    std::vector<std::uint8_t>* built_keys = nullptr, const LiteralPath* checked_path = nullptr) {
  try {
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    const auto descriptors = DescriptorObjects(graph, projected);
    Require(guards.empty() || guards.size() == graph.ops.size(), Error::kDefinition);
    Require(projected.empty() || projected.size() == graph.ops.size(), Error::kDefinition);
    for (std::size_t i = 0; i < guards.size(); ++i) {
      if (guards[i]) Require(guards[i]->value < graph.ops.size() &&
          guards[guards[i]->value] == analysis::OpId{static_cast<std::uint32_t>(i)}, Error::kDefinition);
    }
    std::optional<analysis::MethodOrder> dominators;
    std::optional<LiteralPath> owned_path;
    if (!checked_path) {
      dominators.emplace(Flow(graph, evaluation, cells));
      owned_path.emplace(graph, evaluation, dominators->Tree(), cells, contract);
      checked_path = &*owned_path;
    }
    const auto& path = *checked_path;
    Require(plan.objects.size() <= graph.ops.size() && plan.definitions.size() <= graph.ops.size(), Error::kCoverage);
    Require(plan.nested.empty() || plan.nested.size() == graph.ops.size(), Error::kCoverage);
    Require(plan.repeated_immediates.empty() ||
        (plan.repeated_immediates.size() == graph.ops.size() && plan.nested.size() == graph.ops.size()), Error::kCoverage);
    for (std::size_t i = 0; i < plan.repeated_immediates.size(); ++i) {
      if (plan.repeated_immediates[i])
        Require(!plan.nested[i] && ImmediateCopyOperand(graph, {static_cast<std::uint32_t>(i)}).has_value(), Error::kDefinition);
    }
    Require(plan.staged.empty() || plan.staged.size() == graph.ops.size(), Error::kCoverage);
    std::vector<std::optional<analysis::OpId>> owners;
    std::vector<std::uint8_t> allocations;
    owners.resize(graph.ops.size()); allocations.resize(graph.ops.size());
    Require(plan.names_value.size() == plan.definitions.size(), Error::kCoverage);
    std::size_t next = 0, indexed_next = 0;
    bool check_key_order = false;
    std::vector<std::uint8_t> late_computed_keys;
    std::optional<analysis::OpId> previous_allocation;
    for (const auto& object : plan.objects) {
      Require(object.allocation.value < graph.ops.size() && !allocations[object.allocation.value] &&
          (!previous_allocation || *previous_allocation < object.allocation) &&
          object.first == next && object.count != 0 && object.count <= plan.definitions.size() - next,
          Error::kCoverage);
      previous_allocation = object.allocation;
      Require(object.form == LiteralForm::kExpression || object.form == LiteralForm::kStatements, Error::kDefinition);
      allocations[object.allocation.value] = 1;
      const auto& allocation = graph.ops[object.allocation.value];
      const bool indexed_staged =
          object.form == LiteralForm::kStatements &&
          std::holds_alternative<analysis::ValueArrayAllocation>(
              allocation.operation);
      Require(indexed_staged == object.indexed_first.has_value(),
              Error::kCoverage);
      if (indexed_staged) {
        Require(*object.indexed_first == indexed_next &&
                    indexed_next <= plan.indexed_commits.size() &&
                    object.count <= plan.indexed_commits.size() - indexed_next,
                Error::kCoverage);
        ArrayCursor cursor{};
        cursor.offset = BufferPrefix(plan.buffers, object.allocation, graph);
        for (std::uint32_t p = 0; p < object.count; ++p) {
          const auto id = plan.definitions[object.first + p];
          EvaluationInputScope site(failure,
                                    {EvaluationInputCheck::kLiteralOrder, id});
          auto proof = IndexedArrayElement(graph, id, cursor);
          Require(std::holds_alternative<ArrayInitializationStep>(proof),
                  Error::kDefinition);
          const auto step = std::get<ArrayInitializationStep>(proof);
          Require(plan.indexed_commits[indexed_next++] == step,
                  Error::kCoverage);
          const auto operand =
              path.Resolve(graph.uses[step.value->value].operand);
          if (const auto* value = std::get_if<analysis::ValueId>(&operand))
            Require(graph.values[value->value].domain.IsLanguage(),
                    Error::kDomain);
          cursor = step.after;
        }
      }
      auto prior = object.allocation;
      bool requires_native = indexed_staged || (object.form == LiteralForm::kStatements &&
          !descriptors.empty() && descriptors[object.allocation.value]);
      std::optional<std::uint32_t> previous_index;
      for (std::uint32_t i = 0; i < object.count; ++i) {
        const auto id = plan.definitions[next++];
        Require(id.value < graph.ops.size() && NamesValue(graph.ops[id.value]) == plan.names_value[next - 1],
            Error::kNameSettingProof);
        Require(Allocation(graph, id, path, object.form == LiteralForm::kExpression, failure) == object.allocation && !owners[id.value], Error::kCoverage);
        Require(IsStagedLiteral(&plan, id) == (object.form == LiteralForm::kStatements), Error::kCoverage);
        const auto& op = graph.ops[id.value];
        if (const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&op.operation);
            indexed && indexed->kind == analysis::IndexedDefinition::kOwnStore &&
            std::holds_alternative<analysis::ValueArrayAllocation>(graph.ops[object.allocation.value].operation)) {
          // Native syntax can leave indices absent, but the RHS evaluations
          // must stay in increasing index order. UINT32_MAX is a property
          // name, outside the array index domain (ECMAScript ArrayIndex).
          Require(indexed->index < UINT32_MAX &&
              (!previous_index || indexed->index > *previous_index), Error::kDefinition);
          previous_index = indexed->index;
        }
        if (object.form == LiteralForm::kStatements) {
          requires_native = requires_native || RequiresNativeDefinition(op.operation);
          if (NamesValue(op) && std::holds_alternative<analysis::ValueComputedOwnWrite>(op.operation)) {
            Require(PrivateComputedFunction(graph, path, allocation, id, contract), Error::kNameSettingProof);
          } else if (std::holds_alternative<analysis::ValueComputedOwnWrite>(op.operation)) {
            // Provisional storage identity only. The completed evaluation
            // must absorb this definition into a native aggregate. Its
            // dynamic key still coerces at the original Ark property write.
            Require(IsComputedDataDefinition(op.operation), Error::kNameSettingProof);
            const auto key = path.Resolve(graph.uses[op.first_use.value + 1].operand);
            if (!CoercionPrimitive(graph, key)) {
              if (late_computed_keys.empty()) late_computed_keys.resize(graph.ops.size());
              late_computed_keys[id.value] = 1;
            }
          }
          const auto* named = std::get_if<analysis::ValueOwnWrite>(&op.operation);
          Require(!named || named->name_setting == analysis::PropertyNameSetting::kNone,
              Error::kNameSettingProof);
          Require(plan.nested.empty() || !plan.nested[id.value], Error::kDefinition);
          owners[id.value] = object.allocation; continue;
        }
        EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralOrder, id});
        Require(path.Before(graph.ops[prior.value], op), Error::kDefinition); prior = id;
        const analysis::UseId rhs{op.first_use.value + StoredOrdinal(op)};
        const auto operand = path.Resolve(graph.uses[rhs.value].operand);
        const auto* value = std::get_if<analysis::ValueId>(&operand);
        const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
        const bool nested = result && !plan.nested.empty() && plan.nested[result->op.value] == rhs;
        const bool method = IsProjectedComputedObjectMethod(graph, projected, id.value);
        if (method) Require(result && projected[result->op.value] == object.allocation, Error::kNameSettingProof);
        if (NamesValue(op)) {
          // Native NamedEvaluation precedes definition. Only a private, unique
          // creation inside this construction makes that reordering unobservable.
          // VerifyNesting independently excludes aliases/escapes and preserves
          // the operand/member interval. Anonymous identity is checked with the
          // file-backed child/class tree before publication.
          Require(method || (nested && (std::holds_alternative<analysis::ValueFunctionCreation>(
              graph.ops[result->op.value].operation) ||
              std::holds_alternative<analysis::ValueClassCreation>(graph.ops[result->op.value].operation))),
              Error::kNameSettingProof);
        }
        if (const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation)) {
          const analysis::UseId key_use{op.first_use.value + 1};
          const auto key = path.Resolve(graph.uses[key_use.value].operand);
          const auto* key_id = std::get_if<analysis::ValueId>(&key);
          const auto* key_origin = key_id ? std::get_if<analysis::OpResult>(&graph.values[key_id->value].origin) : nullptr;
          const bool nested_key = key_origin && !plan.nested.empty() && plan.nested[key_origin->op.value] == key_use;
          if (computed->name_setting == analysis::PropertyNameSetting::kNone) {
            // A computed data definition converts the key at the write. Native syntax
            // converts it before the RHS. Available RHSs only read snapshots,
            // and primitive keys cannot call user code. Otherwise the nesting
            // proof must show that the entire inlined RHS is inert.
            Require(IsComputedDataDefinition(op.operation), Error::kDefinition);
            check_key_order |= nested && !CoercionPrimitive(graph, key);
          } else {
            Require(ComputedFunctionNames(contract) && computed->kind == analysis::OwnWriteKind::kStore &&
                computed->name_setting == analysis::PropertyNameSetting::kPropertyKey && (nested || method) &&
                result, Error::kNameSettingProof);
            const auto& rhs_op = graph.ops[result->op.value];
            // A dynamic key can run user code. A class with heritage must
            // finish first, so require Ark's store-time key conversion.
            if (std::holds_alternative<analysis::ValueClassCreation>(rhs_op.operation)) {
              Require(nested && rhs_op.use_count == 1, Error::kNameSettingProof);
              if (!CoercionPrimitive(graph, key) &&
                  !AbsentHeritage(graph, rhs_op, path.Resolve(graph.uses[rhs_op.first_use.value].operand))) {
                Require(contract == SourceContract::kLanguageSourceV10, Error::kNameSettingProof);
                if (late_computed_keys.empty()) late_computed_keys.resize(graph.ops.size());
                late_computed_keys[id.value] = 1;
              }
            } else Require(std::holds_alternative<analysis::ValueFunctionCreation>(rhs_op.operation),
                Error::kNameSettingProof);
            if (nested_key)
              Require(path.Before(graph.ops[key_origin->op.value], graph.ops[result->op.value]), Error::kDefinition);
          }
          if (!nested_key) EarlyValue(graph, plan, allocation, key, path, id, key_use, failure);
        }
        if (nested) Require(path.Before(allocation, graph.ops[result->op.value]), Error::kLateValue);
        else if (!method) EarlyValue(graph, plan, allocation, operand, path, id, rhs, failure);
        owners[id.value] = object.allocation;
      }
      Require(object.requires_native == requires_native, Error::kCoverage);
    }
    Require(next == plan.definitions.size() &&
                indexed_next == plan.indexed_commits.size(),
            Error::kCoverage);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const bool own = (projected.empty() || !projected[i] || IsProjectedComputedObjectMethod(graph, projected, i)) &&
          graph.ops[i].life == analysis::ValueLife::kLive && !path.ReceiverField(graph.ops[i]) &&
          IsLiteralDefinition(graph.ops[i].operation);
      Require(owners[i].has_value() == own && (!IsStagedLiteral(&plan, {static_cast<std::uint32_t>(i)}) || own), Error::kCoverage);
    }
    VerifyStaged(graph, plan, owners, projected, path, failure);
    const auto initialized_receivers = InitializedReceiverChecks(graph, receiver_guards, evaluation);
    VerifyNesting(graph, plan, owners, guards, projected, path, evaluation,
        initialized_receivers, failure, contract, staging, check_key_order, late_computed_keys);
    if (!built_keys) {
      Require(late_computed_keys == plan.late_computed_keys, Error::kDefinition);
    }
    {
      std::vector<std::optional<std::size_t>> objects;
      objects.resize(graph.values.size());
      for (std::size_t i = 0; i < plan.objects.size(); ++i) {
        objects[graph.ops[plan.objects[i].allocation.value].result->value] = i;
      }
      // One census over canonical uses, not one graph/alias walk per field.
      for (std::size_t i = 0; i < graph.uses.size(); ++i) {
        const auto& use = graph.uses[i];
        if (use.life != analysis::ValueLife::kLive) continue;
        const auto operand = path.Resolve(use.operand);
        const auto* value = std::get_if<analysis::ValueId>(&operand);
        if (!value || !objects[value->value]) continue;
        const auto& object = plan.objects[*objects[value->value]];
        if (object.form == LiteralForm::kStatements) continue;
        if (const auto* op = std::get_if<analysis::OpId>(&use.owner)) {
          if (graph.ops[op->value].life != analysis::ValueLife::kLive || path.Alias(*op) || path.Elided(*op)) continue;
          if (IsPrivateLiteralUse(graph, i, *op, object.allocation, owners, projected)) continue;
        }
        if (path.IdentityPhi(use)) continue;
        const auto last = plan.definitions[object.first + std::size_t(object.count) - 1];
        EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralUse, std::get_if<analysis::OpId>(&use.owner) ? std::optional{std::get<analysis::OpId>(use.owner)} : std::nullopt, analysis::UseId{static_cast<std::uint32_t>(i)}, value ? std::optional{*value} : std::nullopt});
        Require(path.After(graph.ops[last.value], use), Error::kObserved);
      }
      if (built_keys) *built_keys = std::move(late_computed_keys);
      return std::uint64_t{};
    }
  } catch (Error error) {
    return error;
  } catch (EvaluationError error) {
    return error == EvaluationError::kResourceLimit ? Error::kResourceLimit :
        error == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kFlow;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<LiteralPlan, LiteralError> BuildLiterals(
    const analysis::ValueProgram& graph, const EvaluationPlan* evaluation, const LiteralPath& path, Guards guards, Guards projected,
    std::span<const analysis::OpId> receiver_guards, const CellEvaluation* cells, EvaluationInputSite* failure, SourceContract contract,
    std::span<const std::optional<std::uint32_t>> buffers, LiteralStaging* staging = nullptr,
    std::span<const std::uint8_t> staged_literals = {}) {
  try {
    LiteralPlan staged_buffers;
    if (!buffers.empty()) {
      Require(buffers.size() == graph.ops.size(), Error::kDefinition);
      staged_buffers.buffers.resize(buffers.size());
      std::copy(buffers.begin(), buffers.end(), staged_buffers.buffers.begin());
    }
    Require(guards.empty() || guards.size() == graph.ops.size(), Error::kDefinition);
    Require(projected.empty() || projected.size() == graph.ops.size(), Error::kDefinition);
    for (std::size_t i = 0; i < guards.size(); ++i) {
      if (guards[i]) Require(guards[i]->value < graph.ops.size() &&
          guards[guards[i]->value] == analysis::OpId{static_cast<std::uint32_t>(i)}, Error::kDefinition);
    }
    Require(graph.ops.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    std::size_t count = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      count += (projected.empty() || !projected[i] || IsProjectedComputedObjectMethod(graph, projected, i)) &&
          op.life == analysis::ValueLife::kLive && !path.ReceiverField(op) && IsLiteralDefinition(op.operation);
    }
    std::vector<FieldOwner> fields;
    LiteralPlan plan{graph.revision, graph.cfg_revision};
    plan.buffers = std::move(staged_buffers.buffers);
    fields.resize(count);
    std::size_t next = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if ((!projected.empty() && projected[i] && !IsProjectedComputedObjectMethod(graph, projected, i)) ||
          op.life != analysis::ValueLife::kLive || path.ReceiverField(op) || !IsLiteralDefinition(op.operation)) continue;
      const analysis::OpId id{static_cast<std::uint32_t>(i)};
      fields[next++] = {Allocation(graph, id, path, false, failure), id};
    }
    std::sort(fields.begin(), fields.end(), [&](const auto& a, const auto& b) {
      return a.allocation != b.allocation ? a.allocation < b.allocation : path.Position(a.definition) < path.Position(b.definition);
    });
    std::size_t objects = 0;
    for (std::size_t i = 0; i < count; ++i) {
      objects += i == 0 || fields[i].allocation != fields[i - 1].allocation;
    }
    plan.objects.resize(objects); plan.definitions.resize(count); plan.names_value.resize(count);
    next = 0;
    for (std::size_t i = 0; i < count; ++i) {
      if (i == 0 || fields[i].allocation != fields[i - 1].allocation)
        plan.objects[next++] = {fields[i].allocation, static_cast<std::uint32_t>(i), 0};
      ++plan.objects[next - 1].count;
      plan.definitions[i] = fields[i].definition;
      plan.names_value[i] = NamesValue(graph.ops[fields[i].definition.value]);
    }
    const auto descriptors = DescriptorObjects(graph, projected);
    for (auto& object : plan.objects) {
      for (std::uint32_t p = 0; p < object.count; ++p) {
        const auto id = plan.definitions[object.first + p];
        if (!path.NativeBefore(object.allocation, graph.ops[id.value])) object.form = LiteralForm::kStatements;
      }
      if (!staged_literals.empty() && staged_literals[object.allocation.value])
        object.form = LiteralForm::kStatements;
      if (object.form == LiteralForm::kStatements) {
        object.requires_native = !descriptors.empty() && descriptors[object.allocation.value];
        if (plan.staged.empty()) plan.staged.resize(graph.ops.size());
        for (std::uint32_t p = 0; p < object.count; ++p) {
          const auto id = plan.definitions[object.first + p];
          plan.staged[id.value] = 1;
          object.requires_native = object.requires_native || RequiresNativeDefinition(graph.ops[id.value].operation);
        }
      }
    }
    std::size_t indexed_count = 0;
    for (auto& object : plan.objects) {
      if (object.form != LiteralForm::kStatements ||
          !std::holds_alternative<analysis::ValueArrayAllocation>(
              graph.ops[object.allocation.value].operation))
        continue;
      Require(indexed_count <= UINT32_MAX &&
                  object.count <= UINT32_MAX - indexed_count,
              Error::kResourceLimit);
      object.indexed_first = static_cast<std::uint32_t>(indexed_count);
      object.requires_native = true;
      indexed_count += object.count;
    }
    plan.indexed_commits.resize(indexed_count);
    for (const auto& object : plan.objects) {
      if (!object.indexed_first) continue;
      ArrayCursor cursor{};
      cursor.offset = BufferPrefix(plan.buffers, object.allocation, graph);
      for (std::uint32_t p = 0; p < object.count; ++p) {
        const auto id = plan.definitions[object.first + p];
        EvaluationInputScope site(failure,
                                  {EvaluationInputCheck::kLiteralOrder, id});
        auto built = IndexedArrayElement(graph, id, cursor);
        Require(std::holds_alternative<ArrayInitializationStep>(built),
                Error::kDefinition);
        const auto step = std::get<ArrayInitializationStep>(built);
        plan.indexed_commits[*object.indexed_first + p] = step;
        cursor = step.after;
      }
    }
    std::vector<std::optional<analysis::OpId>> allocation;
    {
      for (const auto& object : plan.objects) for (std::uint32_t p = 0; p < object.count; ++p) {
        if (object.form == LiteralForm::kStatements) continue;
        const auto& definition = graph.ops[plan.definitions[object.first + p].value];
        for (std::uint32_t ordinal = 1; ordinal < definition.use_count; ++ordinal) {
        const analysis::UseId rhs{definition.first_use.value + ordinal};
        const auto operand = path.Resolve(graph.uses[rhs.value].operand);
        const auto* value = std::get_if<analysis::ValueId>(&operand);
        // A Phi after allocation has no producer operation to nest. Keep its
        // write at the original commit, then independently verify staged
        // ownership, path ordering and visibility on the rebuilt plan.
        if (staging && value && std::holds_alternative<analysis::PhiDefinition>(graph.values[value->value].origin) &&
            !path.Available(*value, graph.ops[object.allocation.value])) {
          staging->Preserve(object.allocation, graph.ops.size());
          continue;
        }
        const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
        if (!result || !(Aggregate(graph.ops[result->op.value].operation) || LiteralExpression(graph, graph.ops[result->op.value], result->op.value, guards, contract,
            ordinal == StoredOrdinal(definition))) ||
            !path.Before(graph.ops[object.allocation.value], graph.ops[result->op.value])) continue;
        if (plan.nested.empty()) {
          plan.nested.resize(graph.ops.size());
          allocation.resize(graph.ops.size());
          for (const auto& field : fields) {
            allocation[field.definition.value] = field.allocation;
          }
        }
        NestUse(graph, plan, result->op, rhs, allocation, staging);
      }}
    }
    if (!plan.nested.empty()) {
      // Consumers follow their inputs in SSA order. A reverse scan visits each
      // late read tree once and identifies the initializer owning each use.
      for (std::size_t i = graph.ops.size(); i-- > 0;) {
        if (!plan.nested[i]) continue;
        EvaluationInputScope site(failure, {EvaluationInputCheck::kLiteralNesting, analysis::OpId{static_cast<std::uint32_t>(i)}, plan.nested[i]});
        const auto parent = std::get<analysis::OpId>(graph.uses[plan.nested[i]->value].owner);
        Require(parent.value > i && allocation[parent.value] &&
                allocation[parent.value]->value < i, Error::kDefinition);
        allocation[i] = allocation[parent.value];
        if (Aggregate(graph.ops[i].operation)) continue;
        const auto& op = graph.ops[i];
        for (std::uint32_t p = 0; p < op.use_count; ++p) {
          const analysis::UseId use{op.first_use.value + p};
          if (ReferenceReceiver(graph, use, path)) continue;
          const auto operand = path.Resolve(graph.uses[use.value].operand);
          if (AbsentHeritage(graph, op, operand)) continue;
          const auto* value = std::get_if<analysis::ValueId>(&operand);
          const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
          if (!result || result->op.value < allocation[i]->value) continue;
          Require(!PredicateSnapshot(graph, op, operand), Error::kLateValue);
          const auto& producer = graph.ops[result->op.value];
          if (!Aggregate(producer.operation) &&
              !LiteralExpression(graph, producer, result->op.value, guards, contract)) {
            // The producer has a valid SSA use but cannot be represented as
            // part of this initializer. Preserve both original evaluation
            // sites and let staged storage prove the allocation stays private.
            Require(staging && graph.values[value->value].domain.IsLanguage(), Error::kLateValue);
            staging->Preserve(*allocation[i], graph.ops.size());
            continue;
          }
          NestUse(graph, plan, result->op, use, allocation, staging);
        }
      }
      // A live use outside the literal also competes with unique nesting.
      // Normalize aliases once per occurrence, including phi and catch uses.
      for (std::uint32_t u = 0; u < graph.uses.size(); ++u) {
        const auto& read = graph.uses[u];
        if (read.life != analysis::ValueLife::kLive) continue;
        const auto* user = std::get_if<analysis::OpId>(&read.owner);
        if (user && (path.Alias(*user) || path.Elided(*user) || path.InitializedGuard(*user) ||
                     graph.ops[user->value].life != analysis::ValueLife::kLive)) continue;
        const auto operand = path.Resolve(read.operand);
        const auto* value = std::get_if<analysis::ValueId>(&operand);
        const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
        if (!result || !plan.nested[result->op.value] || plan.nested[result->op.value] == analysis::UseId{u}) continue;
        if (user && ((!projected.empty() && projected[user->value] && plan.nested[projected[user->value]->value]) ||
                     (plan.nested[user->value] && ReferenceReceiver(graph, {u}, path)) ||
                     path.GuardPeer(guards, result->op) == *user)) continue;
        if (ImmediateCopyOperand(graph, result->op)) RepeatImmediate(plan, result->op);
      }
    }
    if (staging && !staging->allocations.empty()) {
      staging->Close(allocation);
      return Error::kObserved;
    }
    if (staging) staging->reached_verification = true;
    const auto verified = VerifyLiterals(graph, plan, evaluation, guards, projected,
        receiver_guards, cells, failure, contract, staging, &plan.late_computed_keys, &path);
    if (const auto* error = std::get_if<Error>(&verified)) {
      return *error;
    }
    return plan;
  } catch (Error error) { return error;
  } catch (EvaluationError error) {
    return error == EvaluationError::kResourceLimit ? Error::kResourceLimit :
        error == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kFlow;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<LiteralPlan, LiteralError> BuildWithStaging(
    const analysis::ValueProgram& graph, const EvaluationPlan* evaluation, Guards guards, Guards projected,
    std::span<const analysis::OpId> receiver_guards, const CellEvaluation* cells,
    EvaluationInputSite* failure, SourceContract contract,
    std::span<const std::optional<std::uint32_t>> buffers) {
  try {
    // Rebuilding changes only the source plan. The immutable value graph,
    // checked aliases, dominance and effect order are the same through this
    // build and verification. A standalone verifier still checks its inputs.
    const auto dominators = Flow(graph, evaluation, cells);
    const LiteralPath path(graph, evaluation, dominators.Tree(), cells, contract);
    LiteralStaging staging;
    auto result = BuildLiterals(graph, evaluation, path, guards, projected,
        receiver_guards, cells, failure, contract, buffers, &staging);
    const auto* error = std::get_if<LiteralError>(&result);
    if (error && *error == LiteralError::kObserved && !staging.allocations.empty()) {
      if (failure) *failure = {};
      // A shared producer or late Phi can force staging before interval
      // verification runs. Let that verification collect independent effect
      // and catch barriers once, even in the presence of such a producer.
      LiteralStaging barriers;
      result = BuildLiterals(graph, evaluation, path, guards, projected,
          receiver_guards, cells, failure, contract, buffers,
          staging.reached_verification ? nullptr : &barriers, staging.allocations);
      const auto* retry = std::get_if<LiteralError>(&result);
      if (retry && *retry == LiteralError::kObserved && barriers.reached_verification &&
          !barriers.allocations.empty()) {
        for (std::size_t i = 0; i < staging.allocations.size(); ++i)
          staging.allocations[i] |= barriers.allocations[i];
        if (failure) *failure = {};
        result = BuildLiterals(graph, evaluation, path, guards, projected,
            receiver_guards, cells, failure, contract, buffers, nullptr, staging.allocations);
      }
    }
    return result;
  } catch (Error error) { return error; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
bool ArrayOwnsStagedObject(const LiteralPlan& plan, const ObjectInit& object) {
  if (object.form != LiteralForm::kStatements || object.indexed_first || !plan.arrays) return false;
  const auto& uses = plan.arrays->nested;
  return object.allocation.value < uses.size() && uses[object.allocation.value].has_value();
}

bool ArrayOwnsStagedField(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId operation) {
  const auto* arrays = ArrayInitializations(plan);
  if (!arrays || !IsStagedLiteral(&*plan.literals, operation)) return false;
  const auto& field = graph.ops[operation.value];
  const auto base = ResolveEvaluationOperand(plan, graph.uses[field.first_use.value].operand);
  const auto* value = std::get_if<analysis::ValueId>(&base);
  const auto* allocation = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
  return allocation && allocation->op.value < arrays->nested.size() && arrays->nested[allocation->op.value] &&
      std::holds_alternative<analysis::ValueObjectAllocation>(graph.ops[allocation->op.value].operation);
}

std::optional<analysis::ValueOperand> RepeatedLiteralOperand(
    const analysis::ValueProgram& graph, const LiteralPlan* plan, const analysis::ValueOperand& operand) {
  if (!plan || plan->repeated_immediates.empty()) return {};
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  if (!value || value->value >= graph.values.size()) return {};
  const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin);
  if (!result || result->op.value >= plan->repeated_immediates.size() ||
      result->op.value >= graph.ops.size() || !plan->repeated_immediates[result->op.value] ||
      graph.ops[result->op.value].result != *value) return {};
  return ImmediateCopyOperand(graph, result->op);
}

void PinLiteralFieldOperands(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<std::uint8_t> pinned) {
  if (!evaluation.literals) return;
  for (const auto id : evaluation.literals->definitions) {
    if (IsStagedLiteral(&*evaluation.literals, id)) continue;
    const auto& field = graph.ops[id.value];
    for (const auto& use : std::span(graph.uses).subspan(field.first_use.value, field.use_count)) {
      if (use.role != analysis::OperandRole::kKey && use.role != analysis::OperandRole::kStoredValue) continue;
      const auto operand = ResolveEvaluationOperand(evaluation, use.operand);
      if (const auto* value = std::get_if<analysis::ValueId>(&operand))
        if (const auto* producer = std::get_if<analysis::OpResult>(&graph.values[value->value].origin))
          pinned[producer->op.value] = 1;
    }
  }
}

std::variant<LiteralPlan, LiteralError> BuildLiteralPlan(
    const analysis::ValueProgram& graph, Guards guards, Guards projected,
    std::span<const analysis::OpId> receiver_guards, const CellEvaluation* cells, EvaluationInputSite* failure, SourceContract contract,
    std::span<const std::optional<std::uint32_t>> buffers) {
  if (failure) *failure = {};
  return BuildWithStaging(graph, nullptr, guards, projected,
                         receiver_guards, cells, failure, contract, buffers);
}
std::variant<std::uint64_t, LiteralError> VerifyLiteralPlan(
    const analysis::ValueProgram& graph, const LiteralPlan& plan, Guards guards, Guards projected,
    std::span<const analysis::OpId> receiver_guards, const CellEvaluation* cells, EvaluationInputSite* failure, SourceContract contract) {
  if (failure) *failure = {};
  return VerifyLiterals(graph, plan, nullptr, guards, projected, receiver_guards, cells, failure, contract);
}
std::variant<LiteralPlan, LiteralError> BuildPhasedLiteralPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    Guards guards, Guards projected, EvaluationInputSite* failure, std::span<const std::optional<std::uint32_t>> buffers) {
  if (failure) *failure = {};
  return BuildWithStaging(graph, &evaluation, guards, projected, {},
                         nullptr, failure, evaluation.call_spread_contract, buffers);
}
std::variant<std::uint64_t, LiteralError> VerifyPhasedLiteralPlan(
    const analysis::ValueProgram& graph, const LiteralPlan& plan, const EvaluationPlan& evaluation, Guards guards, Guards projected, EvaluationInputSite* failure) {
  if (failure) *failure = {};
  return VerifyLiterals(graph, plan, &evaluation, guards, projected, {}, nullptr, failure, evaluation.call_spread_contract);
}
}  // namespace abcd::source
