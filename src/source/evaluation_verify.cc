// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evaluation_plan.h"
#include "member_installation.h"
#include "private_literal_steps.h"
#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "evaluation_members.h"
#include "sendable_module_binding.h"
#include "evaluation_operands.h"
#include "evaluation_liveness.h"
#include <bit>
#include <new>
#include <stdexcept>
#include <utility>

#include "../analysis/value_edits.h"
#include "../analysis/phased_availability_scope.h"
#include "abcd/analysis/exception_throw_domain.h"
#include "abcd/analysis/value_environment.h"
#include "assignment_values.h"
#include "checked_read_event.h"
#include "numeric_update.h"
#include "derived_native_protocol.h"
#include "edge_copy_index.h"
#include "environment_renewal_binding.h"
#include "evaluation_aliases.h"
#include "evaluation_failure.h"
#include "evaluation_flow.h"
#include "normal_plan_checks.h"
#include "phased_evaluation_check.h"
#include "evaluation_sequence.h"
#include "class_key_operands.h"
#include "direct_class_key.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "function_object.h"
#include "integer_nan.h"
#include "literal_arm_view.h"
#include "literal_field_forest.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "module_evaluation.h"
#include "call_plan.h"
#include "module_guards.h"
#include "object_rest_plan.h"
#include "phase_corridor.h"
#include "phase_evaluation.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using Error = EvaluationError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct EvaluationFrame {
  analysis::OpId op;
  std::uint32_t next_operand = 0;
  std::optional<analysis::OpId> literal_boundary;
  std::size_t argument_prefix = 0;
};
enum class EvaluationVisit : std::uint8_t { kUnseen, kActive, kDone };

bool SameIteratorInput(const ForOfEvaluationInput* a, const ForOfEvaluationInput* b) {
  if (a == b) return true;
  if (!a || !b) return false;
  // Construction copies the borrowed descriptor. The original bytecode,
  // phase analyses and prepared control remain owned by the same method.
  return &a->body == &b->body && &a->regions == &b->regions &&
      &a->control == &b->control && &a->ownership == &b->ownership &&
      a->contract == b->contract && a->HasPreparedControl() == b->HasPreparedControl() &&
      &a->input.flow == &b->input.flow && &a->input.ssa == &b->input.ssa &&
      &a->input.environments == &b->input.environments && &a->input.values == &b->input.values &&
      &a->input.proof == &b->input.proof && &a->input.frame == &b->input.frame;
}
}  // namespace

ScopedPhasedEvaluationCheck* ScopedPhasedEvaluationCheck::Find(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    const ForOfEvaluationInput* iteration) {
  if (active_ && active_->owner_.graph_ == &graph && &active_->owner_.Plan() == &plan &&
      !graph.phases.empty() && plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision &&
      SameIteratorInput(active_->iteration_, iteration))
    return active_;
  return nullptr;
}

std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationForFlow(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, EvaluationFlow flow, const ForOfEvaluationInput* for_of,
    const analysis::ExceptionRegions* exception_regions, ExceptionCopyEmission* pending_emission) {
  if (flow == EvaluationFlow::kNormal && !exception_regions && !for_of && !pending_emission &&
      ScopedNormalPlans::Matches(graph, plan)) {
    return std::uint64_t{1};
  }
  if (flow == EvaluationFlow::kPhased && !exception_regions && !pending_emission &&
      for_of && for_of->MatchesTreeEvaluation(graph, plan)) {
    return std::uint64_t{1};
  }
  auto* shared_check = flow == EvaluationFlow::kPhased && !exception_regions && !pending_emission
      ? ScopedPhasedEvaluationCheck::Find(graph, plan, for_of) : nullptr;
  if (shared_check && shared_check->Verified()) {
    return std::uint64_t{1};
  }
  const ScopedExceptionLayout catch_layout(graph,
      exception_regions ? exception_regions : (for_of ? &for_of->regions.layout : nullptr));
  EvaluationDiagnostic witness(graph);
  const auto Require = [&](bool condition, Error error) { if (!condition) throw EvaluationFailure{error, witness.Get()}; };
  try {
    Require(plan.flow == flow, Error::kUnsupportedOperation);
    Require(!pending_emission || (flow == EvaluationFlow::kPhased &&
        (plan.retained_copy_arms || (plan.result_saved && plan.result_saved->selection_prefixes))), Error::kOwnership);
    Require(!plan.retained_copy_arms || (flow == EvaluationFlow::kPhased &&
        plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
        plan.exception_stage_domain == ExceptionStageDomain::kUniform &&
        plan.phase_selection_placement != PhaseSelectionPlacement::kStatements), Error::kOwnership);
    Require(plan.phase_prefix_domain == PhasePrefixDomain::kPredicate ||
        (flow == EvaluationFlow::kPhased && plan.phase_prefix_domain == PhasePrefixDomain::kSelection),
        Error::kOwnership);
    Require((plan.exception_stage_domain == ExceptionStageDomain::kOriginal ||
        (flow == EvaluationFlow::kPhased && plan.exception_stage_domain == ExceptionStageDomain::kUniform)), Error::kOwnership);
    Require(flow == EvaluationFlow::kPhased || (plan.checked_compositions.empty() && plan.checked_failures.empty()), Error::kOwnership);
    Require(!plan.result_saved || flow == EvaluationFlow::kPhased, Error::kOwnership);
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    Require(plan.operations.size() == graph.ops.size(), Error::kInvalidGraph);
    Require(plan.logical_objects.empty() || plan.logical_objects.size() == graph.ops.size(), Error::kOwnership);
    Require(plan.arguments == graph.arguments, Error::kOwnership);
    Require(plan.guarded_peers.empty() == plan.guarded_reads.empty() &&
        (plan.guarded_peers.empty() || plan.guarded_peers.size() == graph.ops.size()), Error::kOwnership);
    Require(plan.closed_expressions.empty() || (flow == EvaluationFlow::kNormal &&
        plan.closed_expressions.size() == graph.ops.size()), Error::kOwnership);
    Require(plan.normal_expressions.empty() || (flow == EvaluationFlow::kNormal &&
        plan.normal_expressions.size() == graph.ops.size()), Error::kOwnership);
    if (graph.environment_renewal) {
      VerifyRenewalTopologyInput(graph);
    }
    Require(!graph.guarded_catches || graph.guarded_catches->HasOwnedInputs(), Error::kOwnership);
    const auto protocol = VerifyForInEvaluation(graph, plan);
    if (const auto* error = std::get_if<EvaluationFailure>(&protocol)) return *error;
    const auto of=VerifyForOfEvaluation(graph,for_of,plan);
    if(const auto* error=std::get_if<EvaluationFailure>(&of))return *error;
    bool has_template = false, has_notification = false, has_holes = false;
    for (const auto& op : graph.ops) {
      has_template |= IsTemplateObject(op);
      has_notification |= analysis::IsValueOperation<analysis::ValueConcurrentNotification>(op.operation);
      has_holes |= analysis::IsValueOperation<analysis::ValueHole>(op.operation);
    }
    Require(has_notification==plan.concurrent.has_value(),Error::kOwnership);
    if(plan.concurrent) {
      auto checked=VerifyConcurrentCompletion(graph,*plan.concurrent);
      if(const auto* failure=std::get_if<ConcurrentFailure>(&checked)) {
        EvaluationFailure e{failure->kind==ConcurrentError::kResourceLimit?Error::kResourceLimit:
            failure->kind==ConcurrentError::kWorkLimit?Error::kWorkLimit:Error::kOwnership};
        e.evaluation.concurrent=*failure;if(failure->operation)e.evaluation.location=OperationLocation(graph,*failure->operation);return e;
      }
    }
    std::optional<analysis::GuardedReads> replayed_guards;
    const auto* guarded_evidence = analysis::PhasedAvailabilityScope::GuardedEvidence(graph);
    if (!plan.guarded_reads.empty() || plan.guarded_member_operands) {
      Require(flow == EvaluationFlow::kPhased, Error::kOwnership);
      if (!guarded_evidence) {
        auto proof = analysis::ProveGuardedReads(graph);
        if (const auto* error = std::get_if<analysis::GuardedReadError>(&proof)) {
          if (*error == analysis::GuardedReadError::kResourceLimit) return Error::kResourceLimit;
          if (*error == analysis::GuardedReadError::kWorkLimit) return Error::kWorkLimit;
          if (*error == analysis::GuardedReadError::kCatchState) return Error::kCatchState;
          return Error::kOwnership;
        }
        replayed_guards.emplace(std::get<analysis::GuardedReads>(std::move(proof)));
        guarded_evidence = &*replayed_guards;
      }
      const auto& evidence = *guarded_evidence;
      std::size_t found = 0, peers = 0;
      for (std::size_t i = 0; i < plan.guarded_reads.size(); ++i) {
        const auto& pair = plan.guarded_reads[i];
        Require(i == 0 || plan.guarded_reads[i - 1].read < pair.read, Error::kOwnership);
        while (found < evidence.reads.size() && evidence.reads[found].read < pair.read) { ++found; }
        Require(found < evidence.reads.size() && evidence.reads[found] == pair &&
            GuardedPeer(plan, pair.read) == pair.guard && GuardedPeer(plan, pair.guard) == pair.read &&
            GuardedInput(plan, pair.read) && plan.guarded_peers[pair.guard.value]->role == GuardedReadRole::kGuard &&
            plan.guarded_peers[pair.read.value]->value_use == pair.use &&
            plan.guarded_peers[pair.guard.value]->value_use == pair.use, Error::kOwnership);
        if (const auto* read = std::get_if<analysis::SendableLoad>(&graph.ops[pair.read.value].operation)) {
          Require(read->address.depth.value == 0, Error::kOwnership);
        } else {
          Require(bool(plan.cells), Error::kOwnership);
          const auto cell = plan.cells->cells.operations[pair.read.value];
          Require(cell && std::holds_alternative<IncomingCell>(plan.cells->cells.cells[cell->value].storage), Error::kOwnership);
        }
        const auto& guard = plan.operations[pair.guard.value];
        Require(CheckedReadPlacement(plan, pair.read).has_value() &&
            guard.kind == EvaluationKind::kGuardedCellRead && !guard.consumer && !guard.temporary, Error::kOwnership);
      }
      for (const auto& peer : plan.guarded_peers) { peers += peer.has_value(); }
      Require(peers == 2 * plan.guarded_reads.size(), Error::kOwnership);
      if (replayed_guards && !plan.guarded_member_operands) {
        replayed_guards.reset();
        guarded_evidence = nullptr;
      }
    }
    EvaluationFlowOrder dominators;
    const bool needs_order = plan.for_of || plan.exception_stage_domain == ExceptionStageDomain::kUniform ||
        !plan.retained_literal_definitions.empty() || (plan.phis && (plan.phis->has_phi_binding_roots ||
        (plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
         plan.phase_selection_placement != PhaseSelectionPlacement::kStatements)));
    const auto availability = CheckEvaluationFlow(graph, flow, needs_order ? &dominators : nullptr);
    if (const auto* error = std::get_if<EvaluationFailure>(&availability)) return *error;
    Require(plan.holes.has_value() == has_holes, Error::kOwnership);
    if (plan.holes) {
      EvaluationInputSite failure;
      const auto analyzed = AnalyzeHoleProtocol(graph, &failure, plan.for_of ? &*plan.for_of : nullptr);
      const auto* protocol = std::get_if<HoleProtocol>(&analyzed);
      if (!protocol) {
        witness.Edit().plan_cause = std::get<HoleProtocolError>(analyzed);
        witness.Edit().input_check = failure.check; witness.Use(failure.use); witness.Edit().value = failure.value;
        if (failure.operation) witness.Edit().location = OperationLocation(graph, *failure.operation);
        switch (std::get<HoleProtocolError>(analyzed)) {
          case HoleProtocolError::kInput: throw Error::kInvalidGraph;
          case HoleProtocolError::kResourceLimit: throw Error::kResourceLimit;
          case HoleProtocolError::kWorkLimit: throw Error::kWorkLimit;
          case HoleProtocolError::kEscape:
          case HoleProtocolError::kUnguardedThrow: throw Error::kUnsupportedOperation;
        }
      }
      Require(protocol->comparisons == plan.holes->comparisons &&
                  protocol->rethrows == plan.holes->rethrows &&
                  protocol->phi_transport == plan.holes->phi_transport,
              Error::kOwnership);
    }
    if (plan.phis) Require(plan.phis->domain == (has_holes && flow == EvaluationFlow::kPhased
        ? PhiDomain::kHoleTransport : PhiDomain::kLanguage), Error::kOwnership);
    for (std::size_t i = 0; i < plan.receiver_guards.size(); ++i) {
      const auto id = plan.receiver_guards[i];
      Require((i == 0 || plan.receiver_guards[i - 1] < id) && id.value < graph.ops.size(), Error::kOwnership);
      const auto& op = graph.ops[id.value];
      Require(op.life == analysis::ValueLife::kLive && !op.result && op.use_count == 1 &&
          analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation), Error::kOwnership);
      Require(op.first_use.value < graph.uses.size(), Error::kInvalidGraph);
      const auto& use = graph.uses[op.first_use.value];
      Require(use.life == analysis::ValueLife::kLive && use.owner == decltype(use.owner){id} &&
          use.role == analysis::OperandRole::kGuardValue && use.purpose == analysis::ReadPurpose::kProtocol,
          Error::kOwnership);
    }
    if (plan.derived_protocol)
      Require(CheckDerivedNativeProtocol(graph, *plan.derived_protocol),
              Error::kOwnership);
    auto indexed_modules = IndexModuleEvaluations(graph, plan.modules);
    if (const auto* error = std::get_if<EvaluationFailure>(&indexed_modules)) return *error;
    auto module_index = std::get<ModuleEvaluationIndex>(std::move(indexed_modules));


    // These rows belong only to this planning or verification invocation.
    // The published plan and the verifier have disjoint scratch lifetimes.
    PhaseArena scratch;
    std::pmr::vector<std::uint8_t> pinned(graph.ops.size(), 0, &scratch);

    std::pmr::vector<std::uint8_t> literal_allocations{&scratch};
    const auto mark_literal = [&](std::size_t i) {
      if (literal_allocations.empty()) literal_allocations.resize(graph.ops.size());
      literal_allocations[i] = 1;
    };
    std::pmr::vector<EvaluationUses> visible{&scratch};
    std::pmr::vector<std::size_t> environment_epochs{&scratch};
    std::size_t environment_epoch = 0;
    if (plan.sendable_environments) {
      Require(flow == EvaluationFlow::kPhased && !plan.class_projection.sendable_stores.empty(), Error::kOwnership);
      const auto topology = analysis::VerifyPhasedSendableEnvironments(graph, *plan.sendable_environments);
      if (const auto* error = std::get_if<analysis::ValueEnvironmentError>(&topology))
        return *error == analysis::ValueEnvironmentError::kResourceLimit ? Error::kResourceLimit :
            *error == analysis::ValueEnvironmentError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    }
    auto projected = ProjectClassMembers(graph, plan.class_initializers, plan.class_definitions,
        plan.self_order ? &*plan.self_order : nullptr, plan.class_prototype_reads, plan.sendable_environments.get(),
        plan.class_projection.requires_unobserved_head ? ClassStorageSource::kRecord :
        plan.class_projection.sendable_allocation ? ClassStorageSource::kModulePrologue : ClassStorageSource::kExplicit,
        nullptr, PrivateInstallations(plan));
    if (const auto* error = std::get_if<ClassInitializerError>(&projected))
      return *error == ClassInitializerError::kResourceLimit ? Error::kResourceLimit :
          *error == ClassInitializerError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    const auto& projection = std::get<ClassProjection>(projected);
    Require((!plan.sendable_function_storage || flow == EvaluationFlow::kPhased) &&
        CoversSendableHead(graph, projection, plan.sendable_function_storage.get()), Error::kOwnership);

    Require(projection.owners == plan.class_projection.owners && projection.prototypes == plan.class_projection.prototypes &&
            projection.key_evaluations == plan.class_projection.key_evaluations &&
            projection.sendable_stores == plan.class_projection.sendable_stores &&
            projection.requires_unobserved_head == plan.class_projection.requires_unobserved_head &&
            projection.sendable_allocation == plan.class_projection.sendable_allocation,
        Error::kOwnership);
    const ClassKeyOperands class_keys(graph, plan);

    auto members = ProjectEvaluationMembers(graph, projection.owners, plan.object_definitions, guarded_evidence ? guarded_evidence->reads : plan.guarded_reads);
    if (replayed_guards) {
      replayed_guards.reset();
    }
    if (const auto* error = std::get_if<MemberDefinitionError>(&members))
      return *error == MemberDefinitionError::kResourceLimit ? Error::kResourceLimit :
          *error == MemberDefinitionError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    const auto& merged = std::get<MemberDefinitionProjection>(members);

    Require(merged.owners == plan.member_owners &&
        merged.guarded_operands == plan.guarded_member_operands, Error::kOwnership);
    const auto projected_op = [&](std::size_t i) {
      const auto owners = EvaluationMemberOwners(plan);
      return !owners.empty() && owners[i].has_value();
    };
    bool has_definitions = false, has_spread = false;
    bool has_cells = plan.cells && (!plan.cells->cells.demands.empty() || !plan.cells->cells.entry_demands.empty() || !plan.cells->cells.binding_demands.empty());
    bool has_arguments = false, has_object_rest=false;
    std::size_t next_function = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (const auto failure = NameSettingRefusal(graph, {static_cast<std::uint32_t>(i)}, false, plan.call_spread_contract)) return *failure;
      if (const auto failure = DynamicImportRefusal(graph, {static_cast<std::uint32_t>(i)}, plan.call_spread_contract)) return *failure;
      if (const auto failure = WideRangeRefusal(graph, {static_cast<std::uint32_t>(i)}, plan.call_spread_contract)) return *failure;
      if (const auto failure = CallSpreadRefusal(graph, {static_cast<std::uint32_t>(i)}, plan.call_spread_contract)) return *failure;
      const auto shape = op.life == analysis::ValueLife::kLive ? DescribeEvaluation(op.operation) : std::nullopt;
      has_object_rest |= op.life == analysis::ValueLife::kLive && analysis::IsValueOperation<analysis::ValueObjectRest>(op.operation);
      has_arguments |= shape && shape->NeedsArgumentFrame();
      if (op.life == analysis::ValueLife::kLive && IsEnvironmentState(op.operation)) {
        if (environment_epochs.empty()) environment_epochs.resize(graph.ops.size());
        ++environment_epoch;
      }
      if (environment_epoch) environment_epochs[i] = environment_epoch;
      has_spread |= op.life == analysis::ValueLife::kLive && analysis::IsValueOperation<analysis::ValueArraySpread>(op.operation);
      const bool projected = projected_op(i);
      const bool computed_method = projected && ComputedFunctionNames(plan.call_spread_contract) &&
          IsProjectedComputedObjectMethod(graph, EvaluationMemberOwners(plan), i);
      if (projected && !computed_method && !class_keys.Definition({static_cast<std::uint32_t>(i)}) &&
          !DirectClassDefinition(graph, plan, {static_cast<std::uint32_t>(i)})) if (const auto failure = NameSettingRefusal(graph,
          {static_cast<std::uint32_t>(i)}, true)) return *failure;
      has_definitions |= (!projected || computed_method) && op.life == analysis::ValueLife::kLive &&
          IsLiteralDefinition(op.operation) && DynamicInstallation(graph, op) == MemberInstallation::kNone;
      has_cells |= op.life == analysis::ValueLife::kLive && NeedsCellEvaluation(op.operation);
      if (op.life == analysis::ValueLife::kLive &&
          (projection.owners.empty() || !projection.owners[i]) && analysis::IsValueOperation<analysis::ValueFunctionCreation>(op.operation)) {
        Require(next_function < plan.functions.size() && plan.functions[next_function].property == analysis::kNoLiteralProperty &&
            plan.functions[next_function++].creation.value == i, Error::kOwnership);
      } else if (const auto* object = std::get_if<analysis::ValueObjectAllocation>(&op.operation);
                 op.life == analysis::ValueLife::kLive && !projected && object && object->literal) {
        // Zero or more object-literal methods, in strictly increasing key order.
        for (std::optional<std::uint32_t> last; next_function < plan.functions.size() &&
             plan.functions[next_function].creation.value == i; ++next_function) {
          const auto property = plan.functions[next_function].property;
          Require(property != analysis::kNoLiteralProperty && (!last || *last < property), Error::kOwnership);
          last = property;
        }
      }
    }
    Require(next_function == plan.functions.size(), Error::kOwnership);
    Require(has_arguments == graph.arguments.has_value(), Error::kOwnership);
    Require((has_definitions || has_spread) == plan.literals.has_value(), Error::kOwnership);
    Require(has_cells == bool(plan.cells), Error::kOwnership);
    std::optional<VerifiedCellEvaluation> verified_cells;
    if (plan.cells) {
      Require(plan.cells->initialization.closure_writes == (plan.functions.empty()
          ? plan.closure_writes : analysis::ClosureWrites::kLanguage), Error::kOwnership);
      EvaluationInputSite failure;
      const auto checked = VerifiedCellEvaluation::Check(graph, *plan.cells, &failure);
      if (const auto* error = std::get_if<CellEvaluationError>(&checked)) {
        witness.Edit().plan_cause = *error;
        witness.Edit().input_check = failure.check; witness.Use(failure.use); witness.Edit().value = failure.value;
        if (failure.operation) witness.Edit().location = OperationLocation(graph, *failure.operation);
        if (*error == CellEvaluationError::kResourceLimit) return EvaluationFailure{Error::kResourceLimit, witness.Get()};
        if (*error == CellEvaluationError::kWorkLimit) return EvaluationFailure{Error::kWorkLimit, witness.Get()};
        return EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
      }
      verified_cells = std::get<VerifiedCellEvaluation>(checked);
      if (!plan.cells->deferred.empty()) {
        CellEvaluationError failure;
        const auto declarations = VerifyDeferredCells(graph, *plan.cells, &failure);
        if (!declarations) throw failure == CellEvaluationError::kResourceLimit ? Error::kResourceLimit :
            failure == CellEvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
      }
    }
    const auto for_of_uses = plan.for_of ? std::span<const ForOfUseDisposition>(plan.for_of->uses) :
        std::span<const ForOfUseDisposition>{};
    std::optional<VerifiedPhiCopies> verified_phis;
    if (plan.phis) {
      Require(plan.phis->catch_bindings == CatchPhiBindings::kPreserve ||
          plan.exception_stage_domain == ExceptionStageDomain::kUniform, Error::kOwnership);
      const auto kind = flow == EvaluationFlow::kNormal ? PhiFlow::kNormal : PhiFlow::kPhased;
      const auto checked = VerifiedPhiCopies::Check(graph, *plan.phis, kind, for_of_uses);
      if (const auto* error = std::get_if<PhiCopyError>(&checked)) {
        if (*error == PhiCopyError::kResourceLimit) return Error::kResourceLimit;
        if (*error == PhiCopyError::kWorkLimit) return Error::kWorkLimit;
        return Error::kLivePhi;
      }
      verified_phis = std::get<VerifiedPhiCopies>(checked);
    }
    const auto* checked_phis = verified_phis ? &*verified_phis : nullptr;
    const bool has_phi = EvaluationHasLivePhi(graph);
    Require(has_phi == plan.phis.has_value(), Error::kLivePhi);
    Require(plan.exceptions.has_value() == (flow == EvaluationFlow::kPhased && has_phi), Error::kLivePhi);
    if (plan.exceptions) {
      const auto projection = plan.for_of ? ExceptionCopyProjection::kForOfProtocol :
          ExceptionCopyProjection::kOriginal;
      const auto checked = VerifyExceptionCopies(graph, *plan.phis, *plan.exceptions,
          for_of_uses, projection, checked_phis);
      if (const auto* error = std::get_if<ExceptionCopyError>(&checked)) {
        if (*error == ExceptionCopyError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ExceptionCopyError::kWorkLimit) return Error::kWorkLimit;
        return Error::kLivePhi;
      }
    }
    {
      const bool verify_module_copies = plan.exceptions && !plan.modules.empty();
      std::vector<analysis::ValueId> retained_identities;
      const auto aliases = VerifyEvaluationAliases(graph, plan, dominators.Get(), checked_phis,
          verified_cells ? &*verified_cells : nullptr,
          verify_module_copies && !verified_cells ? &retained_identities : nullptr);
      if (const auto* error = std::get_if<EvaluationFailure>(&aliases)) return *error;
      if (verify_module_copies) {
        const auto identities = verified_cells
            ? std::span(verified_cells->Identities(graph, *plan.cells)->canonical)
            : std::span<const analysis::ValueId>(retained_identities);
        const auto module_copies = VerifyModuleCatchCopies(graph, plan, identities);
        if (const auto* error = std::get_if<EvaluationFailure>(&module_copies)) return *error;
      }
    }
    const auto release_order = [&] {
      dominators = {};
    };
    if (plan.retained_literal_definitions.empty()) release_order();
    const auto normalized = VerifyIntegerNaNs(graph, plan);
    if (const auto* error = std::get_if<EvaluationFailure>(&normalized)) return *error;
    if (plan.for_of || (plan.phis && !plan.phis->IdentityRoots().empty()) ||
        (flow == EvaluationFlow::kNormal && ArrayInitializations(plan))) {
      const auto live = VerifyElidedPureEvaluations(graph, plan);
      if (const auto* error = std::get_if<EvaluationFailure>(&live)) return *error;
    }
    for (const auto& function : plan.functions) {
      for (const auto cell : function.captures) {
        Require(plan.cells && cell.value < plan.cells->cells.cells.size(), Error::kOwnership);
      }
    }
    Require(!has_spread || ArrayInitializations(plan), Error::kOwnership);
    if (plan.indexed_array_trial) {
      const auto* trial = ArrayLiteralFor(plan, *plan.indexed_array_trial);
      Require(trial && trial->count && plan.phase_prefix_domain == PhasePrefixDomain::kSelection,
          Error::kOwnership);
    }
    std::pmr::vector<std::optional<analysis::OpId>> literal_projection{&scratch};
    auto projected_literals = EvaluationMemberOwners(plan);
    Require(has_template==bool(plan.templates),Error::kOwnership);
    if(plan.templates){Require(VerifyTemplateConstructions(graph,plan.aliases,plan.call_spread_contract,*plan.templates),Error::kOwnership);
      literal_projection.resize(graph.ops.size());
      for(std::size_t i=0;i<graph.ops.size();++i){literal_projection[i]=plan.templates->owners[i]?plan.templates->owners[i]:(EvaluationMemberOwners(plan).empty()?std::nullopt:EvaluationMemberOwners(plan)[i]);}projected_literals=literal_projection;
    }
    if (const auto* arrays = ArrayInitializations(plan)) {
      Require(!arrays->arrays.empty(), Error::kOwnership);
      const auto proof = VerifyArrayInitializationStructure(graph, *arrays, &plan);
      if (const auto* error = std::get_if<ArrayInitializationError>(&proof)) return
          *error == ArrayInitializationError::kResourceLimit ? Error::kResourceLimit :
          *error == ArrayInitializationError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
      literal_projection.resize(graph.ops.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        if (const auto cell = ArrayCellPostfix(graph, plan, {static_cast<std::uint32_t>(i)})) {
          for (const auto part : {cell->load, cell->update, cell->store})
            Require(plan.operations[part.value].kind == EvaluationKind::kCellUpdate, Error::kOwnership);
        }
        literal_projection[i] = arrays->owners[i] ? arrays->owners[i] :
            (TemplateOwned(plan,{static_cast<std::uint32_t>(i)}) ? plan.templates->owners[i] : (EvaluationMemberOwners(plan).empty() ? std::nullopt : EvaluationMemberOwners(plan)[i]));
      }
      projected_literals = literal_projection;
      for (const auto& array : arrays->arrays) {
        // Recompute observations of the same verified construction atom;
        // ordinary ownership/order verification, not a consumer whitelist,
        // proves whether its one native expression can be inline.
        mark_literal(array.allocation.value);
      }
      for (const auto& item : arrays->steps) if (item.value) {
        const auto operand = ResolveEvaluationOperand(plan, graph.uses[item.value->value].operand);
        if (const auto* value = std::get_if<analysis::ValueId>(&operand))
          if (const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin)) pinned[result->op.value] = 1;
      }
    }
    if (plan.literals) {
      EvaluationInputSite failure;
      const auto checked = flow == EvaluationFlow::kPhased ?
          VerifyPhasedLiteralPlan(graph, *plan.literals, plan, module_index.peers, projected_literals, &failure) :
          VerifyLiteralPlan(graph, *plan.literals, module_index.peers, projected_literals, plan.receiver_guards, plan.cells ? &*plan.cells : nullptr, &failure, plan.call_spread_contract);
      if (const auto* error = std::get_if<LiteralError>(&checked)) {
        witness.Edit().plan_cause = *error;
        witness.Edit().input_check = failure.check; witness.Use(failure.use); witness.Edit().value = failure.value;
        if (failure.operation) witness.Edit().location = OperationLocation(graph, *failure.operation);
        if (*error == LiteralError::kResourceLimit) return EvaluationFailure{Error::kResourceLimit, witness.Get()};
        if (*error == LiteralError::kWorkLimit) return EvaluationFailure{Error::kWorkLimit, witness.Get()};
        return EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
      }
      for (const auto& object : plan.literals->objects) {
        if (object.form == LiteralForm::kStatements) continue;
        if (flow == EvaluationFlow::kNormal) mark_literal(object.allocation.value);
        else pinned[object.allocation.value] = 1;
      }
      PinLiteralFieldOperands(graph, plan, pinned);
    }
    {
      const auto expected = IndexLiteralArmInputs(graph, plan);
      Require(expected == plan.literal_arm_inputs, Error::kOwnership);
      for (std::size_t i = 0; i < expected.size(); ++i) {
        if (expected[i]) {
          pinned[i] = 0;
          mark_literal(i);
        }
      }
      // The independent arm proof needs its full peak. Only writes into
      // the existing pin and allocation columns outlive this replay.
    }
    // Recompute actual observations after identity projection, including uses
    // transported through phi/copy aliases. Each original use is visited once.
    VerifyAssignmentValues(graph, plan, module_index.peers);
    Require(bool(plan.object_rest) == has_object_rest, Error::kOwnership);
    if (has_object_rest) {
      Require(VerifyObjectRests(graph, plan, *plan.object_rest), Error::kOwnership);
      PinObjectRests(plan, pinned);
    }
    visible = IndexEvaluationUses(scratch, graph,plan,module_index,literal_allocations,EvaluationMemberOwners(plan),
        plan.cells ? &*plan.cells : nullptr,plan.receiver_guards);


    std::vector<std::optional<analysis::UseId>> phi_inputs;
    if (plan.phis) {
      {
        const auto literal_ends = plan.literals ? IndexPhiLiteralEnds(graph, *plan.literals) :
            std::vector<std::optional<analysis::OpId>>{};
        phi_inputs = IndexPhiExpressionInputs(graph, *plan.phis, module_index.peers, literal_ends,
            plan.aliases, &plan, exception_regions);
      }
    }
    const auto logical_inputs = FindLogicalLeftInputs(graph, plan);

    VerifyLogicalValues(graph, plan, &class_keys, dominators.Get(), visible);
    release_order();
    // Indexed and computed definitions and object mutations cannot publish as Set
    // statements. The complete native aggregate projection must own every
    // original property commit, including those after a conditional.
    if (plan.literals)
      for (const auto& object : plan.literals->objects) {
        if (!object.requires_native || PrivateLiteralSteps(graph, plan, object)) continue;
        // Array replay has already proved the nested operand order and privacy.
        // Its fields must all stay in that one expression, never in a second
        // logical projection or an independent assignment.
        if (ArrayOwnsStagedObject(*plan.literals, object)) {
          Require(plan.operations[object.allocation.value].kind == EvaluationKind::kNestedLiteral &&
              (plan.logical_objects.empty() || !plan.logical_objects[object.allocation.value]), Error::kOwnership);
          for (const auto id : std::span(plan.literals->definitions).subspan(object.first, object.count))
            Require(plan.operations[id.value].kind == EvaluationKind::kInitializer &&
                ArrayOwnsStagedField(graph, plan, id), Error::kOwnership);
          continue;
        }
        if (plan.logical_objects.empty() ||
            !plan.logical_objects[object.allocation.value]) {
          auto evidence = EvaluationAt(graph, plan, object.allocation,
                                       EvaluationObligation::kProjection);
          evidence.plan_cause = LiteralError::kDefinition;
          evidence.input_check = EvaluationInputCheck::kLiteralStagedStorage;
          throw EvaluationFailure{Error::kUnsupportedOperation, evidence};
        }
        Require(plan.logical_objects[object.allocation.value] ==
                    plan.literals->definitions[object.first + object.count - 1],
                Error::kOwnership);
        for (std::uint32_t i = 0; i < object.count; ++i) {
          Require(plan.operations[plan.literals->definitions[object.first + i]
                                      .value]
                          .kind == EvaluationKind::kInitializer,
                  Error::kOwnership);
        }
      }

    // These independent replays borrow the same allowance. Their scratch
    // storage dies before the next proof; only work is cumulative.
    { VerifyNumericUpdates(graph,plan);}
    { VerifyMemberUpdates(graph,plan);}
    ExceptionCopyEmission rebuilt_emission;
    {
      if (pending_emission) {
        // An unpublished placement changes which expression owns a save.
        // Derive and check the replacement here with the same exception
        // proof used for published plans. It stays live through replay.
        rebuilt_emission = BuildExceptionCopyEmission(graph, plan);
      } else VerifyExceptionCopyEmission(graph, plan);
    }
    // Cross-block events are not erased: the independent corridor certificate
    // proves ordered intervals and final throw owners. The forest below must
    // still visit every operation exactly once.
    const auto cross = [&](std::size_t i) {
      return (i<MemberUpdates(plan).owned.size() && MemberUpdates(plan).owned[i]) || CrossEvaluationInline(graph, plan, analysis::OpId{static_cast<std::uint32_t>(i)});
    };
    const auto skip_order = [&](std::uint32_t i) {
      // Normal member updates consume their Set occurrence in the enclosing
      // operand forest. Their independently checked internal ports retain
      // their original order within that single expression evaluation.
      return cross(i) && !(flow == EvaluationFlow::kNormal &&
          MemberUpdateAt(plan, {i}));
    };
    const EvaluationSequence sequence(graph, plan);
    const auto& argument_prefixes = plan.argument_prefixes;
    if (!argument_prefixes.roots.empty()) {
      Require(plan.receiver_uses == ReceiverUses::kMemberReference &&
          argument_prefixes.operands.size() == graph.uses.size() &&
          argument_prefixes.owners.size() == graph.ops.size(), Error::kOwnership);
      ReceiverArgumentUses receiver_uses(graph, plan);
      std::size_t count = 0;
      for (std::size_t i = 0; i < graph.uses.size(); ++i) {
        const auto range = argument_prefixes.operands[i];
        if (!range.count) {
          Require(!range.logical_reference, Error::kOwnership);
          continue;
        }
        Require(!range.logical_reference || flow == EvaluationFlow::kNormal, Error::kOwnership);
        Require(range.first <= argument_prefixes.roots.size() &&
            range.count <= argument_prefixes.roots.size() - range.first, Error::kOwnership);
        const auto& use = graph.uses[i];
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        Require(owner && EagerCallArgument(graph.ops[owner->value], use), Error::kOwnership);
        const analysis::UseId argument{static_cast<std::uint32_t>(i)};
        const bool first_argument = FirstEagerCallArgument(graph.ops[owner->value], argument);
        const bool linear_entry = flow == EvaluationFlow::kNormal && first_argument;
        auto before = MemberProperty(graph, plan, *owner);
        Require(before.has_value(), Error::kOwnership);
        const auto prefixes = argument_prefixes.For(argument);
        for (std::size_t position = 0; position < prefixes.size(); ++position) {
          const auto prefix = prefixes[position];
          Require(prefix.value < graph.ops.size(), Error::kOwnership);
          const auto& root = graph.ops[prefix.value];
          const auto& placement = plan.operations[prefix.value];
          const bool owned = range.logical_reference ? DiscardedArgumentEffect(root, placement) :
              ArgumentWriteEffect(graph, plan, prefix) ||
              (linear_entry ? LinearArgumentEffect(root, placement) : NormalDiscardedExpression(root, placement)) ||
              (flow == EvaluationFlow::kPhased && DiscardedCheckedRead(plan, prefix));
          const bool saved_prefix = !owned && !range.logical_reference &&
              ((flow == EvaluationFlow::kNormal && ArgumentLiteralSave(graph, plan, argument) == prefix) ||
               (position + 1 < prefixes.size() &&
                (ArgumentPrefixSnapshot(graph, plan, prefixes[position + 1],
                  [&](analysis::OpId save) { return save == prefix; }) ||
                 (flow == EvaluationFlow::kPhased && ArgumentAssignmentSave(graph, plan, argument) == prefix)))) &&
              ArgumentSnapshotReadsFollow(graph, plan, prefix, argument);
          Require(argument_prefixes.owners[prefix.value] == argument &&
              (owned || saved_prefix || (!range.logical_reference && receiver_uses.MatchesPrefix(prefixes, position, argument))) &&
              !LiteralFieldPrefix(plan, prefix) && (flow == EvaluationFlow::kPhased ||
                  range.logical_reference ||
                  (sequence.Before(*before, prefix) && sequence.Before(prefix, *owner))), Error::kOrder);
          before = prefix; ++count;
        }
      }
      std::size_t owned = 0;
      for (const auto& use : argument_prefixes.owners) { owned += use.has_value(); }
      Require(count == argument_prefixes.roots.size() && count == owned, Error::kOwnership);
    } else Require(argument_prefixes.operands.empty() && argument_prefixes.owners.empty(), Error::kOwnership);
    const auto literal_prefixes = flow == EvaluationFlow::kNormal
        ? IndexNormalLiteralPrefixes(graph, plan, sequence)
        : NormalLiteralReplay{};

    // VerifyLogicalValues already replayed these exact selection operands and
    // literal field forests. Keep its current language-effect cache entry.
    const auto& checked_emission = pending_emission ? rebuilt_emission : plan.exception_emission;
    const auto expressions = VerifyPhaseExpressionForest(graph, plan,
        CheckedPhaseProjection{checked_emission}, class_keys);
    if (const auto* error = std::get_if<EvaluationFailure>(&expressions)) return *error;

    // Reuse the deepest expression stack across roots. No frame reference
    // survives a push. The visit marks still enforce acyclic ownership.
    std::pmr::vector<EvaluationFrame> stack{&scratch};
    // Reserve a shallow expression path once, then grow on demand.
    stack.reserve(std::min<std::size_t>(graph.ops.size(), 16));
    std::pmr::vector<EvaluationVisit> visits(graph.ops.size(), EvaluationVisit::kUnseen, &scratch);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      witness.At(plan, {static_cast<std::uint32_t>(i)}, EvaluationObligation::kPlan);
      const auto& published = plan.operations[i];
      Require(!published.projected_snapshot || (flow == EvaluationFlow::kNormal &&
          published.kind == EvaluationKind::kPredicateSnapshot && published.consumer && !plan.logical_values.empty()),
          Error::kOwnership);
      Require(published.logical_observations == LogicalObservations::kOrdinary ||
          (published.logical_observations == LogicalObservations::kJoint && flow == EvaluationFlow::kNormal &&
           !plan.logical_values.empty() && published.kind == EvaluationKind::kLogicalValue), Error::kOwnership);
      Require(!published.copies_selection_arms ||
          (flow == EvaluationFlow::kNormal && published.kind == EvaluationKind::kLogicalValue &&
           !plan.logical_values.empty() && plan.phis), Error::kOwnership);
      const auto placement = BeforeLogicalFusion(graph, plan, i);
      // Pinning is consumed once, in operation order. Reuse each byte for
      // the reconstructed kind until the order walk of this same const plan.
      const bool is_pinned = pinned[i] != 0;
      pinned[i] = static_cast<std::uint8_t>(placement.kind);
      const bool literal_repeated = plan.literals && i < plan.literals->repeated_immediates.size() &&
          plan.literals->repeated_immediates[i];
      if (const auto* arrays = ArrayInitializations(plan);
          arrays && i < arrays->repeated_immediates.size() && arrays->repeated_immediates[i])
        Require(literal_repeated, Error::kOwnership);
      if (placement.repeats_immediate)
        Require(flow == EvaluationFlow::kPhased && ImmediateCopyOperand(graph, {static_cast<std::uint32_t>(i)}),
            Error::kOwnership);
      const bool repeated = literal_repeated || placement.repeats_immediate;
      if (repeated) Require(placement.kind == EvaluationKind::kElidedPure, Error::kOwnership);
      // Array ports also carry an independently verified nested/initializer placement.
      if (plan.member_updates && MemberUpdateIntrinsic(plan, {static_cast<std::uint32_t>(i)}) &&
          !(ArrayInitializations(plan) && ArrayInitializations(plan)->Mutation({static_cast<std::uint32_t>(i)}))) {
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (!plan.normal_expressions.empty() && plan.normal_expressions[i]) {
        Require(placement.kind == EvaluationKind::kInline && placement.consumer == plan.normal_expressions[i] &&
            !placement.temporary, Error::kOwnership);
      }
      if (!plan.closed_expressions.empty() && plan.closed_expressions[i]) {
        Require(IsClosedPureValue(graph, {static_cast<std::uint32_t>(i)}) &&
            placement.kind == EvaluationKind::kInline && placement.consumer == plan.closed_expressions[i] &&
            !placement.temporary, Error::kOwnership);
      }
      if(op.life==analysis::ValueLife::kLive&&analysis::IsValueOperation<analysis::ValueConcurrentNotification>(op.operation)) {
        Require(plan.concurrent&&plan.concurrent->members[i]&&placement.kind==EvaluationKind::kConcurrentNotification&&!placement.consumer&&!placement.temporary,Error::kOwnership);
        visits[i]=EvaluationVisit::kDone;continue;
      }
      Require(placement.kind!=EvaluationKind::kConcurrentNotification,Error::kOwnership);
      if (ForOfOperation(plan,{static_cast<std::uint32_t>(i)})) {
        Require(placement.kind==EvaluationKind::kForOfEvent && !placement.consumer && !placement.temporary,Error::kOwnership);
        visits[i]=EvaluationVisit::kDone;continue;
      }
      Require(placement.kind!=EvaluationKind::kForOfEvent,Error::kOwnership);
      if (ForInOperation(plan, {static_cast<std::uint32_t>(i)})) {
        Require(placement.kind == EvaluationKind::kForInEvent && !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone; continue;
      }
      Require(placement.kind != EvaluationKind::kForInEvent, Error::kOwnership);
      // A private template array can also be nested in the template pair.
      // Only a use consumed by the verified template may lose literal placement.
      const auto nested_use = NestedLiteralUse(plan, {static_cast<std::uint32_t>(i)});
      const bool nested = nested_use && !(TemplateOwned(plan, {static_cast<std::uint32_t>(i)}) &&
                                          TemplateHidden(plan, *nested_use));
      Require(nested == (placement.kind == EvaluationKind::kNestedLiteral), Error::kOwnership);
      if (op.life != analysis::ValueLife::kLive) {
        Require(placement.kind == EvaluationKind::kRemoved && !placement.consumer && !placement.temporary,
                Error::kOwnership);
        continue;
      }
      if(TemplateOwned(plan,{static_cast<std::uint32_t>(i)})){Require(placement.kind==EvaluationKind::kTemplateConstruction&&!placement.consumer&&!placement.temporary,Error::kOwnership);visits[i]=EvaluationVisit::kDone;continue;}
      Require(placement.kind!=EvaluationKind::kTemplateConstruction,Error::kOwnership);
      if (IsArrayInitialization(plan, {static_cast<std::uint32_t>(i)})) {
        Require(placement.kind == (IsArrayCursor(plan, {static_cast<std::uint32_t>(i)}, graph) ?
            EvaluationKind::kArrayCursor : EvaluationKind::kInitializer) && !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone; continue;
      }
      Require(placement.kind != EvaluationKind::kArrayCursor, Error::kOwnership);
      if (std::binary_search(plan.receiver_guards.begin(), plan.receiver_guards.end(), analysis::OpId{static_cast<std::uint32_t>(i)})) {
        Require(placement.kind == EvaluationKind::kReceiverGuard && !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone; continue;
      }
      Require(placement.kind != EvaluationKind::kReceiverGuard, Error::kOwnership);
      const analysis::OpId id{static_cast<std::uint32_t>(i)};
      if (GuardedPeer(plan, id)) {
        // The checked read owns the paired guard. A Phi input must also match
        // the exact independently indexed edge use.
        const auto owner = CheckedReadPlacement(plan, id);
        if (owner == CheckedReadOwner::kPhiInput)
          Require(i < phi_inputs.size() && phi_inputs[i] && placement.consumer == phi_inputs[i], Error::kOwnership);
        if (!GuardedInput(plan, id) || owner == CheckedReadOwner::kLiteral)
          visits[i] = EvaluationVisit::kDone;
        continue;
      }
      Require(placement.kind != EvaluationKind::kGuardedCellRead, Error::kOwnership);
      const bool cell_guard = plan.cells &&
          IsInitializedCellGuard(graph, *plan.cells, analysis::OpId{static_cast<std::uint32_t>(i)});
      Require(cell_guard == (placement.kind == EvaluationKind::kCellGuard), Error::kOwnership);
      if (cell_guard) {
        Require(!placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone; continue;
      }
      if (projected_op(i)) {
        Require(placement.kind == EvaluationKind::kMemberProjection && !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone; continue;
      }
      Require(placement.kind != EvaluationKind::kMemberProjection, Error::kOwnership);
      const bool native_allocation = projection.sendable_allocation == id ||
          (plan.sendable_function_storage && plan.sendable_function_storage->head == id);
      Require(native_allocation == (placement.kind == EvaluationKind::kModulePrologue), Error::kOwnership);
      if (native_allocation) {
        Require(!placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (placement.kind == EvaluationKind::kCellUpdate) {
        Require(!placement.temporary, Error::kOwnership);
        if (flow == EvaluationFlow::kNormal) {
          const auto cell = CellPostfixOwning(graph, plan, id);
          Require(!placement.consumer && cell && plan.operations[cell->load.value].kind == EvaluationKind::kCellUpdate &&
              plan.operations[cell->store.value].kind == EvaluationKind::kCellUpdate &&
              (plan.operations[cell->conversion.value].kind == EvaluationKind::kInline ||
               ArrayCellPostfix(graph, plan, cell->conversion)), Error::kOwnership);
        }
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (placement.kind == EvaluationKind::kPostfixUpdate) {
        // Re-derived: the paired ToNumeric is an inline expression whose
        // scratch holds this result; no syntax of its own.
        const auto source = PostfixSource(graph, plan, analysis::OpId{static_cast<std::uint32_t>(i)});
        Require(source && !placement.consumer && !placement.temporary &&
            plan.operations[source->value].kind == EvaluationKind::kInline, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (placement.kind == EvaluationKind::kElidedPure) {
        Require(CanElideEvaluation(graph, plan, analysis::OpId{static_cast<std::uint32_t>(i)}) &&
            !placement.consumer && !placement.temporary, Error::kOwnership);
        // Independent local closure check, not a rerun of the mark algorithm.
        // Retained consumers and physical snapshots must keep their producer.
        if (op.result && !repeated) {
          for (auto use = graph.values[op.result->value].first_use; use;
               use = graph.uses[use->value].next) {
            const auto& occurrence = graph.uses[use->value];
            const auto demand = PhiInputDemand(graph, plan, *use);
            if (!demand || !SameCopyValue(*demand, occurrence.operand)) continue;
            const auto* owner = std::get_if<analysis::OpId>(&occurrence.owner);
            witness.Use(*use);
            const bool protocol_use = InstallationFlag(graph, occurrence, plan.call_spread_contract) || IsArrayCursorInput(graph, plan, graph.uses[use->value]) ||
                (owner && ForOfOperation(plan, *owner));
            Require(protocol_use || (owner &&
                (BeforeLogicalFusion(graph, plan, owner->value).kind == EvaluationKind::kElidedPure ||
                 (ArrayInitializations(plan) && plan.operations[owner->value].kind == EvaluationKind::kAlias) ||
                 (plan.cells && IsInitializedCellGuard(graph, *plan.cells, *owner)))),
                Error::kOwnership);
          }
        }
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (placement.kind == EvaluationKind::kAlias) {
        Require(op.result &&
            ResolveEvaluationValue(plan, *op.result) != *op.result &&
            !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (IsEnvironmentState(op.operation)) {
        Require(plan.cells && placement.kind == EvaluationKind::kEnvironment &&
            !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      if (analysis::IsValueOperation<analysis::ValueGuard>(op.operation) &&
          !module_index.peers.empty() && module_index.peers[i]) {
        Require(placement.kind == EvaluationKind::kModuleGuard && !placement.consumer && !placement.temporary,
            Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
        continue;
      }
      const auto shape = DescribeMemberEvaluation(graph, op, plan.call_spread_contract);
      if (const auto error = CheckArgumentSnapshot(graph, op)) return *error;
      Require(shape.has_value(), Error::kUnsupportedOperation);
      Require(shape->Count() == op.use_count && shape->expression == op.result.has_value(), Error::kInvalidGraph);
      EvaluationReads reads;
      Require(reads.Bind(graph, id, *shape), Error::kInvalidGraph);
      const auto* class_key = class_keys.Conversion(id);
      if (class_key)
        Require(placement.kind == EvaluationKind::kInline && placement.consumer == class_key->key &&
            !placement.temporary && !is_pinned &&
            (flow == EvaluationFlow::kPhased || sequence.Before(id, class_key->creation)), Error::kOwnership);
      if (!IsReceiverField(graph, op, plan.aliases) && (!IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, {static_cast<std::uint32_t>(i)}) || placement.kind == EvaluationKind::kInitializer) && IsLiteralDefinition(op.operation) && DynamicInstallation(graph, op) == MemberInstallation::kNone) {
        // Fresh LiteralPlan proved these definitions unobservable until complete.
        // They execute in object syntax, not as ordinary ordered heap writes;
        // producer snapshots remain pinned before allocation, never duplicated.
        Require(plan.literals && placement.kind == EvaluationKind::kInitializer &&
            !placement.consumer && !placement.temporary, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
      } else if (placement.kind == EvaluationKind::kNestedLiteral) {
        Require(NestedLiteralUse(plan, {static_cast<std::uint32_t>(i)}) &&
            placement.consumer == NestedLiteralUse(plan, {static_cast<std::uint32_t>(i)}) &&
            !placement.temporary && op.result, Error::kOwnership);
        visits[i] = EvaluationVisit::kDone;
      } else if (placement.kind == EvaluationKind::kPhiInput) {
        witness.Obligation(EvaluationObligation::kPhiInput);
        // VerifyLogicalValues already rebuilt the original phi sink, private
        // construction census and forward effect interval for a logical object.
        // Its construction-base uses are not extra external observations.
        const bool object=!plan.logical_objects.empty() && plan.logical_objects[i].has_value();
        const bool assignment = placement.consumer && AssignmentProducer(plan, *placement.consumer) == analysis::OpId{static_cast<std::uint32_t>(i)};
        Require((op.result || assignment) && !placement.temporary && placement.consumer &&
            (object || (!is_pinned &&
                ((!phi_inputs.empty() && phi_inputs[i] == placement.consumer) ||
                 (!plan.literal_arm_inputs.empty() && plan.literal_arm_inputs[i] == placement.consumer)) &&
                visible[i].first == placement.consumer && !visible[i].multiple)),Error::kOwnership);
      } else if (placement.kind == EvaluationKind::kLogicalLeft) {
        witness.Obligation(EvaluationObligation::kLogicalInput);
        // VerifyLogicalValues replays all original observations and the
        // construction interval for a literal left operand.
        const bool construction = !plan.logical_objects.empty() && plan.logical_objects[i];
        Require(!is_pinned && op.result && !placement.temporary && placement.consumer &&
            (construction || (!logical_inputs.empty() && logical_inputs[i] == placement.consumer)), Error::kOwnership);
      } else if (placement.kind == EvaluationKind::kInline) {
        if (class_key) {
          if (const auto error = reads.Check(graph, graph.uses[op.first_use.value], *shape, 0)) return *error;
          continue; // The class operand traversal below owns it.
        }
        witness.Obligation(EvaluationObligation::kInlineConsumer);
        Require(!is_pinned || (cross(i) && PhaseCorridors::Aggregate(op.operation)), Error::kOwnership);
        Require((op.result || MemberUpdateAt(plan,{static_cast<std::uint32_t>(i)}) || (i < plan.assignment_consumers.size() && plan.assignment_consumers[i])) && placement.consumer && !placement.temporary, Error::kOwnership);
        Require(placement.consumer->value < graph.uses.size(), Error::kOwnership);
        const auto& use = graph.uses[placement.consumer->value];
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        if (!plan.closed_expressions.empty() && plan.closed_expressions[i]) {
          Require(visible[i].first == placement.consumer && !visible[i].multiple && owner, Error::kOwnership);
        }
        // A saved selection's register copy is also read after its first test;
        // those reads are of the save (SavedTransport).
        const bool saved = op.result && SavedTransport(graph, plan, *op.result).has_value();
        if (!cross(i)) {
          Require(visible[i].first == placement.consumer && (!visible[i].multiple || saved) && owner &&
              sequence.Before({static_cast<std::uint32_t>(i)}, *owner) &&
              (graph.ops[owner->value].block == op.block ||
               (!plan.normal_expressions.empty() && plan.normal_expressions[i] == placement.consumer)),
              Error::kOwnership);
        }
        Require(!PredicateSnapshot(graph, graph.ops[owner->value], use.operand), Error::kOwnership);
        const auto consumer_shape = DescribeMemberEvaluation(graph, graph.ops[owner->value], plan.call_spread_contract);
        Require(consumer_shape && !consumer_shape->NeedsSnapshot(plan, *owner, use.role), Error::kOrder);
      } else {
        witness.Obligation(EvaluationObligation::kRootTemporary);
        Require(placement.kind == EvaluationKind::kRoot && !placement.consumer, Error::kOwnership);
        witness.Obligation(EvaluationObligation::kTemporaryPresence);
        const auto visible_uses = visible[i];
        const auto reason = RootTemporaryReason(graph, plan, id, visible_uses);
        witness.ExpectConsumer(visible_uses.first);
        Require(reason.has_value() == placement.temporary.has_value(), Error::kOwnership);
        if (reason) {
          witness.Obligation(EvaluationObligation::kTemporaryReason);
          witness.ExpectTemporary(reason);
          Require(placement.temporary == reason, Error::kOwnership);
        }
      }
      for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
        const auto& use = graph.uses[op.first_use.value + ordinal];
        if(TemplateHidden(plan,{op.first_use.value+ordinal}))continue;
        if (const auto error = reads.Check(graph, use, *shape, ordinal)) return *error;
      }
    }
    const auto replay_kind = [&kinds = std::as_const(pinned)](std::size_t i) {
      return static_cast<EvaluationKind>(kinds[i]);
    };
    witness.Reset();
    std::size_t next_op = 0;
    std::optional<analysis::OpId> fused_guard;
    for (std::size_t group = 0; group < sequence.Groups(); ++group) {
      const auto end = sequence.End(group);
      auto expected = next_op;
      const auto expected_op = [&] { return sequence.At(expected).value; };
      const auto skip_pure = [&] {
        if (expected < end && fused_guard && fused_guard->value == expected_op()) {
          Require(replay_kind(expected_op()) == EvaluationKind::kModuleGuard, Error::kOrder);
          ++expected; fused_guard.reset();
        }
        while (expected < end) {
          const auto i = expected_op();
          if (TemplateOwned(plan, {i}) || graph.ops[i].life != analysis::ValueLife::kLive) {
            ++expected;
            continue;
          }
          const auto kind = replay_kind(i);
          if (kind == EvaluationKind::kArrayCursor || PostfixConstituent(kind) ||
              ForInOperation(plan, {i}) || ForOfOperation(plan, {i}) ||
              kind == EvaluationKind::kConcurrentNotification || kind == EvaluationKind::kMemberProjection ||
              kind == EvaluationKind::kReceiverGuard || kind == EvaluationKind::kCellGuard ||
              kind == EvaluationKind::kGuardedCellRead || kind == EvaluationKind::kElidedPure ||
              kind == EvaluationKind::kAlias || kind == EvaluationKind::kInitializer ||
              kind == EvaluationKind::kNestedLiteral || kind == EvaluationKind::kEnvironment ||
              kind == EvaluationKind::kModulePrologue ||
              (kind == EvaluationKind::kModuleGuard && !module_index.peers.empty() && module_index.peers[i] &&
               (cross(module_index.peers[i]->value) ||
                replay_kind(module_index.peers[i]->value) == EvaluationKind::kNestedLiteral)) ||
              skip_order(i) || MemberUpdateIntrinsic(plan, {i}) || !sequence.Ordered(graph.ops[i])) {
            ++expected;
            continue;
          }
          break;
        }
      };
      for (auto cursor = next_op; cursor < end; ++cursor) {
        const auto i = sequence.At(cursor).value;
        if ((!literal_prefixes.previous_field.empty() && literal_prefixes.previous_field[i]) ||
            (flow == EvaluationFlow::kNormal && argument_prefixes.Owns({i}) &&
                !argument_prefixes.InLogicalReference(*argument_prefixes.owners[i]))) continue;
        // The phi root moves only across inert trailing control, proved above.
        // Expanding it here checks its subtree's original effect order exactly.
        const auto root_kind = replay_kind(i);
        if (root_kind != EvaluationKind::kRoot && root_kind != EvaluationKind::kPhiInput) continue;
        witness.At(plan, {static_cast<std::uint32_t>(i)}, EvaluationObligation::kDuplicateVisit);
        Require(visits[i] == EvaluationVisit::kUnseen, Error::kOwnership);
        stack.push_back({{static_cast<std::uint32_t>(i)}, 0});
        visits[i] = EvaluationVisit::kActive;
        while (!stack.empty()) {
          auto& frame = stack.back();
          const auto& op = graph.ops[frame.op.value];
          const EvaluationOperands operands{op, MemberUpdateAt(plan, frame.op)};
          const auto keys = class_keys.ForClass(frame.op);
          if (frame.next_operand < operands.Size()) {
            const auto use_id = operands[frame.next_operand];
            // Logical reference replay already checked the relocation. The
            // local walk still checks the store's original operand forest.
            const auto prefixes = flow == EvaluationFlow::kNormal && !argument_prefixes.InLogicalReference(use_id)
                ? argument_prefixes.For(use_id) : std::span<const analysis::OpId>{};
            if (frame.argument_prefix < prefixes.size()) {
              const auto prefix = prefixes[frame.argument_prefix++];
              Require(visits[prefix.value] == EvaluationVisit::kUnseen && stack.size() < graph.ops.size(), Error::kOwnership);
              visits[prefix.value] = EvaluationVisit::kActive;
              stack.push_back({prefix, 0, frame.literal_boundary});
              continue;
            }
            frame.argument_prefix = 0; ++frame.next_operand;
            if (InstallationFlag(graph, graph.uses[use_id.value], plan.call_spread_contract) || TemplateHidden(plan,use_id) || MemberUpdateWire(plan,use_id) || IsMemberReceiver(graph, plan, graph.uses[use_id.value]))
              continue;
            const auto result = EvaluationProducer(graph, plan, use_id);
            if (!result || MemberUpdateIntrinsic(plan,*result)) continue;
            witness.At(plan, *result, EvaluationObligation::kOperandOwnership);
            witness.ExpectOperand(use_id, frame.op, true);
            const auto& producer = graph.ops[result->value];
            const auto producer_kind = replay_kind(result->value);
            if (producer_kind == EvaluationKind::kInline || producer_kind == EvaluationKind::kLogicalLeft) {
              Require(BeforeLogicalFusion(graph, plan, result->value).consumer == use_id && (producer.block == op.block || cross(result->value) ||
                       (!plan.normal_expressions.empty() && plan.normal_expressions[result->value] == use_id && sequence.Before(*result, frame.op))) &&
                      visits[result->value] == EvaluationVisit::kUnseen, Error::kOwnership);
              Require(stack.size() < graph.ops.size(), Error::kResourceLimit);
              visits[result->value] = EvaluationVisit::kActive;
              stack.push_back({*result, 0, frame.literal_boundary});
            } else {
              if (ForOfOperation(plan,*result)) {
                // Only the success value is an ordinary source result. Internal
                // iterator/state dependencies cannot enter a body expression.
                const auto member=plan.for_of->identity.operations[result->value];
                Require(member && member->role==ForOfRole::kValue,Error::kOwnership);continue;
              }
              if (ForInOperation(plan, *result)) {
                // The closed protocol proof checked all external key uses on
                // the not-done edge. No ordinary expression/temporary is claimed.
                const auto operand = ResolveEvaluationOperand(plan, graph.uses[use_id.value].operand);
                const auto* value = std::get_if<analysis::ValueId>(&operand);
                Require(value && value->value < plan.for_in->values.size(), Error::kOwnership);
                const auto member = plan.for_in->values[value->value];
                Require(member && member->role == ForInRole::kNextResult, Error::kOwnership);
                continue;
              }
              // A postfix update's value is its ToNumeric's scratch, written by
              // that inline expression; the expression has already completed.
              // Only the native update's own conversion reads its absorbed load.
              if (producer_kind == EvaluationKind::kCellUpdate) {
                const auto cell = AbsorbedCellPostfix(graph, plan, frame.op);
                Require(cell && cell->load == *result, Error::kOwnership);
                continue;
              }
              if (producer_kind == EvaluationKind::kPostfixUpdate) {
                const auto source = PostfixSource(graph, plan, *result);
                Require(source && visits[source->value] == EvaluationVisit::kDone, Error::kUnavailableValue);
                continue;
              }
              Require(producer_kind == EvaluationKind::kRoot, Error::kOwnership);
              const bool owned_prefix = flow == EvaluationFlow::kNormal &&
                  argument_prefixes.Owns(*result) && sequence.Before(*result, frame.op) &&
                  !argument_prefixes.InLogicalReference(*argument_prefixes.owners[result->value]);
              Require((producer.block != op.block && !owned_prefix) || visits[result->value] == EvaluationVisit::kDone,
                      Error::kUnavailableValue);
            }
          } else if (frame.next_operand - operands.Size() < keys.size()) {
            const auto& key = keys[frame.next_operand++ - operands.Size()];
            witness.At(plan, key.conversion, EvaluationObligation::kOperandOwnership);
            Require(visits[key.conversion.value] == EvaluationVisit::kUnseen && stack.size() < graph.ops.size(), Error::kOwnership);
            visits[key.conversion.value] = EvaluationVisit::kActive;
            stack.push_back({key.conversion, 0, frame.literal_boundary});
          } else {
            witness.At(plan, frame.op, EvaluationObligation::kPlan);
            // Check the final expression root, not only the immediate
            // consumer: a pure wrapper must not carry a closure past pop/push.
            if (!environment_epochs.empty() && CapturesEnvironment(op.operation))
              Require(environment_epochs[frame.op.value] == environment_epochs[i], Error::kOrder);
            if (sequence.Ordered(op) && !skip_order(frame.op.value)) {
              Require(!frame.literal_boundary || sequence.Before(*frame.literal_boundary, frame.op), Error::kOrder);
              skip_pure();
              Require(expected < end && expected_op() == frame.op.value, Error::kOrder);
              ++expected;
              if (analysis::IsValueOperation<analysis::ValueModuleRead>(op.operation) &&
                  !module_index.peers.empty() && module_index.peers[frame.op.value]) {
                if (flow == EvaluationFlow::kPhased) {
                  Require(!fused_guard && !module_index.peers.empty() &&
                      module_index.peers[frame.op.value], Error::kOrder);
                  fused_guard = module_index.peers[frame.op.value];
                } else {
                  // Consume the second original event at this same root, not by
                  // trusting a Language result domain or skipping arbitrary guards.
                  // Only pure register copies may separate the pair; they are
                  // not ordered events, so the guard is the next ordered event.
                  const auto guard = module_index.peers[frame.op.value];
                  Require(guard && sequence.Position(*guard) >= expected && sequence.Position(*guard) < end &&
                      CopyOnlyModuleGuardInterval(graph, frame.op, *guard) &&
                      replay_kind(guard->value) == EvaluationKind::kModuleGuard, Error::kOrder);
                  expected = sequence.Position(*guard) + 1;
                }
              }
            }
            visits[frame.op.value] = EvaluationVisit::kDone;
            if (!literal_prefixes.next.empty() && literal_prefixes.next[frame.op.value]) {
              const auto prefix = *literal_prefixes.next[frame.op.value];
              Require(visits[prefix.value] == EvaluationVisit::kUnseen, Error::kOwnership);
              visits[prefix.value] = EvaluationVisit::kActive;
              frame = {prefix, 0, literal_prefixes.previous_field[prefix.value]};
            } else stack.pop_back();
          }
        }
      }
      skip_pure();
      witness.Reset();
      if (expected < end) witness.At(plan, {expected_op()}, EvaluationObligation::kPlan);
      Require(expected == end, Error::kOrder);
      next_op = end;
    }
    witness.Reset();
    Require(next_op == graph.ops.size() && !fused_guard, Error::kInvalidGraph);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      witness.At(plan, {static_cast<std::uint32_t>(i)}, EvaluationObligation::kLiveCoverage);
      Require(graph.ops[i].life != analysis::ValueLife::kLive || visits[i] == EvaluationVisit::kDone,
              Error::kOwnership);
    }
    if (pending_emission) *pending_emission = std::move(rebuilt_emission);
    if (shared_check) shared_check->Publish();
    return std::uint64_t{};
  } catch (TreeStructureError error) {
    // A failed structural proof is not evidence of exhausted memory.
    switch (error) {
      case TreeStructureError::kWorkLimit: return Error::kWorkLimit;
      case TreeStructureError::kResourceLimit: return Error::kResourceLimit;
      case TreeStructureError::kRange: case TreeStructureError::kOwnership:
      case TreeStructureError::kScope: case TreeStructureError::kBinding:
      case TreeStructureError::kName: case TreeStructureError::kTarget:
      case TreeStructureError::kOrigin: case TreeStructureError::kUnsupportedSyntax:
      case TreeStructureError::kGlobalShadowed: case TreeStructureError::kRegExpSyntax:
      case TreeStructureError::kRegExpUnproven: case TreeStructureError::kRegExpSource:
      case TreeStructureError::kContract: return EvaluationFailure{Error::kOwnership, witness.Get()};
    }
    return EvaluationFailure{Error::kOwnership, witness.Get()};
  } catch (const EvaluationFailure& error) { return error;
  } catch (Error error) { return EvaluationFailure{error, witness.Get()};
  } catch (MemberUpdateError) { return Error::kOwnership;
  } catch (LiteralEventError) {
    return Error::kOwnership;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan) {
  return VerifyEvaluationForFlow(graph, plan, EvaluationFlow::kNormal);
}
std::variant<std::uint64_t, EvaluationFailure> VerifyPhasedEvaluationPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    const ForOfEvaluationInput* for_of, const analysis::ExceptionRegions* exception_regions) {
  return VerifyEvaluationForFlow(graph, plan, EvaluationFlow::kPhased, for_of, exception_regions);
}
}  // namespace abcd::source
