// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "evaluation_plan.h"
#include "member_installation.h"
#include "private_literal_steps.h"
#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "forward_value_regions.h"
#include "../analysis/phased_availability_scope.h"
#include "object_rest_plan.h"
#include "recovery_scratch.h"
#include "numeric_update.h"
#include "effect_order.h"
#include "evaluation_operands.h"
#include "class_key_operands.h"
#include "direct_class_key.h"
#include "evaluation_members.h"
#include "sendable_module_binding.h"
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include "assignment_values.h"
#include "call_plan.h"
#include "evaluation_aliases.h"
#include "evaluation_failure.h"
#include "evaluation_flow.h"
#include "evaluation_sequence.h"
#include "evaluation_liveness.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "integer_nan.h"
#include "literal_arm_view.h"
#include "literal_field_forest.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "module_evaluation.h"
#include "phase_composition.h"
#include "phase_corridor.h"
#include "phase_evaluation.h"
#include "tree_checks.h"
namespace abcd::source {
namespace {
using Error = EvaluationError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct EffectInterval { std::uint32_t count = 0; std::uint32_t end = 0; };
enum class AssignmentProposal { kNone, kPending, kUnplaced };
struct EvaluationSyntaxChoices {
  bool assignments = true;
  bool postfix = true;
  std::vector<analysis::OpId> excluded_updates;
};
struct EvaluationSyntaxCensus {
  bool arguments = false;
  bool object_rest = false;
  bool array_spread = false;
  bool cells = false;
  bool writes = false;
  bool calls_with_arguments = false;
  bool explicit_receiver = false;
  bool member_write = false;
  bool float_copy = false;
  bool conversions = false;
  bool numeric_updates = false;
};
struct EvaluationInputChecks {
  ClassPrototypeReads named_prototypes;
  bool notification = false;
  bool template_object = false;
  bool enumeration = false;
  bool holes = false;
};
// Each owner lives inside one graph and source contract. Every candidate
// still proves placement, references and effects for its own schedule.
struct EvaluationInputFacts {
  std::optional<EvaluationSyntaxCensus> syntax;
  std::optional<EvaluationInputChecks> checks;
};
enum class RetainedNativeFields { kDefer, kRetry };
struct LiteralProjectionRetry {
  bool expand_selection_domain = false;
  bool uniform_catch = false;
  bool array_catch_bindings = false;
  std::optional<analysis::OpId> retain_indexed_selections;
  std::vector<analysis::OpId> field_calls;
  bool separate_field_prefixes = false;
  std::optional<analysis::OpId> restore_allocation;
  bool pending_native_object = false;
  bool native_after_retention = false;
  std::optional<analysis::OpId> failed_indexed;
  std::optional<analysis::OpId> indexed_array_trial;
  RetainedNativeFields retained_native = RetainedNativeFields::kDefer;
  void ResetEvidence() {
    expand_selection_domain = false;
    uniform_catch = false;
    array_catch_bindings = false;
    retain_indexed_selections.reset();
    field_calls.clear();
    failed_indexed.reset();
    pending_native_object = false;
    native_after_retention = false;
  }
};
std::variant<EvaluationPlan, EvaluationFailure> FinishResultSavedEvaluation(
    const analysis::ValueProgram&, EvaluationPlan,
    const ForOfEvaluationInput*, const analysis::ExceptionRegions*);
std::variant<EvaluationPlan, EvaluationFailure> BuildEvaluationAttempt(
    const analysis::ValueProgram& graph, std::span<const DeferredCellInitialization> declarations,
    std::span<const MemberDefinitionSite> object_definitions, IncomingCells incoming, std::span<const FunctionBinding> functions,
    std::span<const ModuleEvaluation> modules, EvaluationFlow flow,
    std::shared_ptr<const CellEvaluation>& prepared_cells,
    EvaluationInputFacts& facts,
    std::span<const CellDemand> demands,
    std::span<const ClassInitializerCall> initializers,
    analysis::ClosureWrites closure_writes,
    std::span<const ClassDefinitionSite> definitions,
    std::span<const analysis::OpId> receiver_guards,
    std::span<const IncomingCell> entry_demands,
    std::span<const CellStorage> binding_demands,
    const ClassSelfOrder* self_order = nullptr,
    std::span<const ClassPrototypeRead> prototype_reads = {},
    ArraySourceInput array_source = {}, bool assignments = true,
    AssignmentProposal* assignment_proposal = nullptr,
    std::span<const analysis::GuardedRead> guarded = {},
    const ForOfEvaluationInput* for_of = nullptr,
    const DerivedNativeProtocol* derived = nullptr,
    PhasePrefixDomain phased_prefixes = PhasePrefixDomain::kPredicate,
    PhaseSelectionDomain selection_placement = PhaseSelectionPlacement::kExpression,
    ExceptionStageDomain staging = ExceptionStageDomain::kOriginal,
    bool* retryable = nullptr,
    bool postfix = false, bool* postfix_marked = nullptr,
    std::span<const analysis::OpId> postfix_skip = {},
    std::vector<analysis::OpId>* postfix_unplaced = nullptr,
    std::span<const std::optional<analysis::ValueId>> snapshot_aliases = {},
    EvaluationPlan::CellCoverage cell_coverage = EvaluationPlan::CellCoverage::kAccesses,
    ReceiverUses receiver_uses = ReceiverUses::kMemberReference,
    const analysis::ExceptionRegions* exception_regions = nullptr,
    std::shared_ptr<const ForOfEvaluationPlan>* iterator_proof = nullptr,
    const std::shared_ptr<const analysis::ValueEnvironments>& sendable_environments = {},
    ClassStorageSource class_storage = ClassStorageSource::kExplicit,
    CatchPhiBindings catch_bindings = CatchPhiBindings::kPreserve,
    LiteralProjectionRetry* literal_retry = nullptr, const EvaluationClassInput& class_input = {},
    std::span<const analysis::OpId> repeated_immediates = {},
    std::span<const std::optional<analysis::UseId>> rejected_assignments = {},
    std::vector<std::optional<analysis::UseId>>* unplaced_assignments = nullptr,
    std::span<const analysis::OpId> lexical_receiver_checks = {}) {
  if (retryable) *retryable = false;
  EvaluationDiagnostic witness(graph);
  const auto Require = [&](bool condition, Error error) { if (!condition) throw EvaluationFailure{error, witness.Get()}; };
  if (literal_retry) literal_retry->ResetEvidence();
  EvaluationPlan plan{graph.revision, graph.cfg_revision, {}};
  const auto needs_native_storage = [&](const ObjectInit& object) {
    return object.requires_native &&
        (plan.logical_objects.empty() || !plan.logical_objects[object.allocation.value]) &&
        !ArrayOwnsStagedObject(*plan.literals, object);
  };
  const auto iterator_setup = [&]() -> std::optional<EvaluationFailure> {
    const auto error = BuildForOfEvaluation(graph, *for_of, plan, iterator_proof);
    return error;
  };
  const auto assemble = [&]() -> std::optional<EvaluationFailure> {
    Require(incoming == IncomingCells::kReject || incoming == IncomingCells::kConditional, Error::kUnsupportedOperation);
    if (for_of && iterator_proof && *iterator_proof)
      if (const auto error = iterator_setup()) return *error;
    EvaluationFlowOrder phased_dominators;
    const bool retain_arrays = flow == EvaluationFlow::kPhased && phased_prefixes == PhasePrefixDomain::kSelection;
    const auto availability = CheckEvaluationFlow(graph, flow,
        retain_arrays || for_of ? &phased_dominators : nullptr);
    if (const auto* error = std::get_if<EvaluationFailure>(&availability)) return *error;
    Require(graph.ops.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    const bool has_phi = EvaluationHasLivePhi(graph);
    plan.cell_coverage = cell_coverage;
    plan.flow = flow;
    plan.phase_prefix_domain = phased_prefixes;
    plan.phase_selection_placement = selection_placement.placement;
    plan.retain_indexed_selections = selection_placement.retain_indexed_selections;
    plan.retain_branch = selection_placement.retain_branch;
    plan.eager_references.assign(selection_placement.eager_references.begin(), selection_placement.eager_references.end());
    plan.invocation_end = selection_placement.invocation_end;
    if (const auto* projection = selection_placement.projection; projection) {
      const auto& skeleton = projection->skeleton;
      const auto phase_block = [&](ControlId id) -> std::optional<analysis::WorkBlockId> {
        if (id.value >= projection->units.size() || id.value >= skeleton.nodes.size() ||
            !std::holds_alternative<std::monostate>(skeleton.nodes[id.value].synthetic)) return {};
        const auto* unit = std::get_if<PhaseControlUnit>(&projection->units[id.value]);
        return unit ? std::optional{unit->block} : std::nullopt;
      };
      auto& placements = plan.phase_selection_controls;
      const auto record = [&](analysis::WorkBlockId block, std::optional<analysis::WorkBlockId> join) {
        Require(GrowSyntax(placements, 1), Error::kResourceLimit);
        placements.push_back({block, join});
      };
      if (skeleton.forward_regions) {
        const auto local = LocalForwardValueRegions(*skeleton.forward_regions);
        plan.phase_selection_placement = local.empty() ?
            PhaseSelectionPlacement::kStatements : PhaseSelectionPlacement::kValueRegions;
        for (const auto& region : local) for (const auto original : std::span(region.blocks).first(region.blocks.size() - 1)) {
          const ControlId id{original.value};
          const auto block = phase_block(id);
          if (!block) continue;
          const auto& node = skeleton.nodes[id.value];
          if (!node.arms) continue;
          const auto join = node.next ? phase_block(*node.next) : std::nullopt;
          if (!node.next || join) record(*block, join);
        }
      } else if (has_phi) {
        // A projected decision can own both terminal arms even when original
        // SSA reports a join. A root expression would consume those arms
        // without a source continuation for its consumer. Keep the original
        // assignments and transfers in that layout.
        for (std::uint32_t i = 0; i < skeleton.nodes.size(); ++i) {
          const auto& node = skeleton.nodes[i];
          if (!node.arms || node.next) continue;
          if (const auto block = phase_block({i})) record(*block, {});
        }
      }
      std::sort(placements.begin(), placements.end(), [&](const auto& a, const auto& b) {
        return a.header < b.header;
      });
      placements.erase(std::unique(placements.begin(), placements.end(), [&](const auto& a, const auto& b) {
        return a == b;
      }), placements.end());
    }
    plan.receiver_uses = receiver_uses;
    plan.exception_stage_domain = staging;
    plan.call_spread_contract = array_source.contract;
    if (!facts.checks) {
      EvaluationInputChecks checked;
      bool has_class = false, computed_name = false;
      for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
        const analysis::OpId id{i};
        const auto& op = graph.ops[i];
        if (const auto failure = NameSettingRefusal(graph, id, false, array_source.contract)) return *failure;
        if (const auto failure = DynamicImportRefusal(graph, id, array_source.contract)) return *failure;
        if (const auto failure = WideRangeRefusal(graph, id, array_source.contract)) return *failure;
        if (const auto failure = CallSpreadRefusal(graph, id, array_source.contract)) return *failure;
        checked.template_object |= IsTemplateObject(op);
        checked.notification |= analysis::IsValueOperation<analysis::ValueConcurrentNotification>(op.operation);
        checked.enumeration |= op.life == analysis::ValueLife::kLive &&
            analysis::IsValueOperation<analysis::ValueEnumeration>(op.operation);
        checked.holes |= analysis::IsValueOperation<analysis::ValueHole>(op.operation);
        if (flow == EvaluationFlow::kPhased && array_source.contract == SourceContract::kLanguageSourceV10 &&
            op.life == analysis::ValueLife::kLive) {
          has_class |= std::holds_alternative<analysis::ValueClassCreation>(op.operation);
          const auto* own = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
          computed_name |= own && own->name_setting == analysis::PropertyNameSetting::kPropertyKey;
        }
      }
      // A computed name-setting store may uniquely own a class despite a
      // compiler-generated read of its fixed prototype. Resolve only named
      // keys here. ProjectClassMembers independently checks the identity
      // and rejects observations through copies and exception snapshots.
      if (has_class && computed_name && !array_source.names.empty()) {
        auto found = FindClassPrototypeReads(graph);
        if (const auto* error = std::get_if<ClassPrototypeError>(&found))
          return *error == ClassPrototypeError::kResourceLimit ? Error::kResourceLimit :
              *error == ClassPrototypeError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
        checked.named_prototypes = std::get<ClassPrototypeReads>(std::move(found));
        std::erase_if(checked.named_prototypes.reads, [&](const auto& site) {
          return !HasClassPrototypeKey(site, array_source.constants, array_source.names, {});
        });
      }
      facts.checks.emplace(std::move(checked));
    }
    const auto& input = *facts.checks;
    if (flow == EvaluationFlow::kPhased) prototype_reads = input.named_prototypes.reads;
    const bool has_template = input.template_object;
    const bool has_holes = input.holes;
    if(input.notification) {
      auto proof=BuildConcurrentCompletion(graph);
      if(const auto* failure=std::get_if<ConcurrentFailure>(&proof)) {
        EvaluationFailure e{failure->kind==ConcurrentError::kResourceLimit?Error::kResourceLimit:
            failure->kind==ConcurrentError::kWorkLimit?Error::kWorkLimit:Error::kOwnership};
        e.evaluation.concurrent=*failure;if(failure->operation)e.evaluation.location=OperationLocation(graph,*failure->operation);return e;
      }
      plan.concurrent=std::get<ConcurrentCompletion>(std::move(proof));
    }
    // Increment I connects the two phased production callers. Normal-flow
    // enumeration keeps its existing refusal until its event-order adapter is
    // implemented; raw protocol proofs alone never authorize expression fusion.
    if (input.enumeration && flow == EvaluationFlow::kPhased) {
      if (const auto error = BuildForInEvaluation(graph, plan)) return *error;
    }
    if (for_of && !plan.for_of)
      if (const auto error = iterator_setup()) return *error;
    if (!guarded.empty()) {
      Require(flow == EvaluationFlow::kPhased, Error::kOwnership);
      plan.guarded_reads.assign(guarded.begin(), guarded.end());
      plan.guarded_peers.resize(graph.ops.size());
      for (const auto& pair : guarded) {
        Require(pair.read != pair.guard && pair.read.value < graph.ops.size() && pair.guard.value < graph.ops.size() &&
            !plan.guarded_peers[pair.read.value] && !plan.guarded_peers[pair.guard.value], Error::kOwnership);
        plan.guarded_peers[pair.read.value] = GuardedReadPeer{pair.guard, GuardedReadRole::kRead, pair.use};
        plan.guarded_peers[pair.guard.value] = GuardedReadPeer{pair.read, GuardedReadRole::kGuard, pair.use};
      }
    }
    if (derived) {
      plan.derived_protocol.emplace();
      const auto copy = [&](auto& to, const auto& from) {
        using T = typename std::decay_t<decltype(to)>::value_type;
        to.assign(from.begin(), from.end());
      };
      copy(plan.derived_protocol->calls, derived->calls);
      copy(plan.derived_protocol->returns, derived->returns);
      copy(plan.derived_protocol->reads, derived->reads);
      copy(plan.derived_protocol->bindings, derived->bindings);
      copy(plan.derived_protocol->implicit_returns, derived->implicit_returns);
    }
    plan.closure_writes = closure_writes;
    plan.arguments = graph.arguments;
    plan.receiver_guards.assign(receiver_guards.begin(), receiver_guards.end());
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
    if (self_order) {
      Require(!self_order->Stores(graph).empty(),Error::kOwnership);
      plan.self_order = *self_order;
    }
    plan.private_installations = class_input.private_installations;
    auto projected = ProjectClassMembers(graph, initializers, definitions,
        plan.self_order ? &*plan.self_order : nullptr, prototype_reads, sendable_environments.get(),
        class_storage, class_input.initializers, PrivateInstallations(plan));
    if (const auto* error = std::get_if<ClassInitializerError>(&projected))
      return *error == ClassInitializerError::kResourceLimit ? Error::kResourceLimit :
          *error == ClassInitializerError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    plan.class_projection = std::get<ClassProjection>(std::move(projected));
    plan.sendable_function_storage = array_source.constants.sendable_function_storage;
    Require((!plan.sendable_function_storage || flow == EvaluationFlow::kPhased) &&
        CoversSendableHead(graph, plan.class_projection, plan.sendable_function_storage.get()), Error::kOwnership);
    if (!plan.class_projection.sendable_stores.empty()) plan.sendable_environments = sendable_environments;
    const auto* member_guards = analysis::PhasedAvailabilityScope::GuardedEvidence(graph);
    auto members = ProjectEvaluationMembers(graph, plan.class_projection.owners, object_definitions, member_guards ? member_guards->reads : plan.guarded_reads);
    if (const auto* error = std::get_if<MemberDefinitionError>(&members))
      return *error == MemberDefinitionError::kResourceLimit ? Error::kResourceLimit :
          *error == MemberDefinitionError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    auto merged = std::get<MemberDefinitionProjection>(std::move(members));
    plan.member_owners = std::move(merged.owners);
    plan.guarded_member_operands = merged.guarded_operands;
    plan.object_definitions.assign(object_definitions.begin(), object_definitions.end());
    plan.class_initializers.assign(initializers.begin(), initializers.end());
    plan.class_definitions.assign(definitions.begin(), definitions.end());
    plan.class_prototype_reads.assign(prototype_reads.begin(), prototype_reads.end());
    const auto projected_op = [&](std::size_t i) {
      const auto owners = EvaluationMemberOwners(plan);
      return !owners.empty() && owners[i].has_value();
    };
    const ClassKeyOperands class_keys(graph, plan);
    // A buffered allocation owns one function binding per method property.
    // Charge actual rows and verify their creation/property ownership.
    plan.functions.reserve(functions.size());
    for (const auto& function : functions) {
      FunctionBinding owned{function.creation, function.child};
      owned.property = function.property;
      owned.captures.reserve(function.captures.size());
      for (const auto cell : function.captures) { owned.captures.push_back(cell); }
      plan.functions.push_back(std::move(owned));
    }
    Require(modules.size() <= graph.ops.size(), Error::kOwnership);
    plan.modules.reserve(modules.size());
    for (const auto& module : modules) { plan.modules.push_back(module); }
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
    const auto& syntax = *facts.syntax;
    // MemberProperty requires a live explicit receiver and Candidate needs
    // a named or computed write. Placement and aliases remain attempt-local.
    const bool member_updates = syntax.explicit_receiver && syntax.member_write;
    const bool has_spread = syntax.array_spread;
    const bool has_object_rest = syntax.object_rest;
    bool has_definitions = false;
    bool has_length_write = false;
    const bool has_constants = array_source.constants.operations.size() == graph.ops.size();
    const bool has_cells = syntax.cells || !demands.empty() || !entry_demands.empty() || !binding_demands.empty();
    std::size_t next_function = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      has_length_write |= has_constants && op.life == analysis::ValueLife::kLive &&
          analysis::IsValueOperation<analysis::ValueOwnWrite>(op.operation) &&
          ArrayLengthOperation(op, array_source.constants.operations[i], array_source.names) == ArrayLengthAccess::kWrite;
      const bool projected = projected_op(i);
      const bool computed_method = projected && ComputedFunctionNames(plan.call_spread_contract) &&
          IsProjectedComputedObjectMethod(graph, EvaluationMemberOwners(plan), i);
      if (projected && !computed_method && !class_keys.Definition({static_cast<std::uint32_t>(i)}) &&
          !DirectClassDefinition(graph, plan, {static_cast<std::uint32_t>(i)})) if (const auto failure = NameSettingRefusal(graph,
          {static_cast<std::uint32_t>(i)}, true)) return *failure;
      has_definitions |= (!projected || computed_method) && op.life == analysis::ValueLife::kLive &&
          IsLiteralDefinition(op.operation) && DynamicInstallation(graph, op) == MemberInstallation::kNone;
      if (op.life == analysis::ValueLife::kLive &&
          (plan.class_projection.owners.empty() || !plan.class_projection.owners[i]) && analysis::IsValueOperation<analysis::ValueFunctionCreation>(op.operation)) {
        Require(next_function < functions.size() && functions[next_function].property == analysis::kNoLiteralProperty &&
            functions[next_function++].creation.value == i, Error::kOwnership);
      } else if (const auto* object = std::get_if<analysis::ValueObjectAllocation>(&op.operation);
                 op.life == analysis::ValueLife::kLive && !projected && object && object->literal) {
        // Zero or more object-literal methods, in key order.
        while (next_function < functions.size() && functions[next_function].creation.value == i) {
          Require(functions[next_function++].property != analysis::kNoLiteralProperty, Error::kOwnership);
        }
        // Creation is ordered, not intrinsically a statement. Environment
        // fences below prevent its subtree from crossing implicit scope state.
      }
    }
    Require(next_function == functions.size(), Error::kOwnership);
    Require(syntax.arguments == graph.arguments.has_value(), Error::kOwnership);
    if (has_holes) {
      EvaluationInputSite failure;
      auto analyzed = AnalyzeHoleProtocol(graph, &failure, plan.for_of ? &*plan.for_of : nullptr);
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
      plan.holes = std::get<HoleProtocol>(std::move(analyzed));
    }
    if (has_cells && !prepared_cells) {
      const auto writes = functions.empty() ? closure_writes : analysis::ClosureWrites::kLanguage;
      EvaluationInputSite failure;
      auto built = flow == EvaluationFlow::kPhased
          ? BuildPhasedCellEvaluation(graph, incoming, writes, demands, &failure, entry_demands)
          : BuildCellEvaluation(graph, incoming, writes, demands, entry_demands, &failure, binding_demands);
      if (const auto* error = std::get_if<CellEvaluationError>(&built)) {
        witness.Edit().plan_cause = *error;
        witness.Edit().input_check = failure.check; witness.Use(failure.use); witness.Edit().value = failure.value;
        if (failure.operation) witness.Edit().location = OperationLocation(graph, *failure.operation);
        if (*error == CellEvaluationError::kResourceLimit) return EvaluationFailure{Error::kResourceLimit, witness.Get()};
        if (*error == CellEvaluationError::kWorkLimit) return EvaluationFailure{Error::kWorkLimit, witness.Get()};
        return EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
      }
      auto cells = std::get<CellEvaluation>(std::move(built));
      if (!declarations.empty()) {
        // Declaration ownership is an input to expression placement. A first
        // store observed through a child's TDZ must remain a declaration, not
        // an assignment result. Reuse the common activation proof before any
        // assignment proposal; the family still verifies capture publication.
        std::optional<std::size_t> rejected;
        CellEvaluationError failure;
        const auto marked = MarkDeferredCells(graph, cells, declarations, &rejected, &failure);
        if (!marked) {
          witness.Edit().plan_cause = failure;
          if (failure == CellEvaluationError::kResourceLimit) throw EvaluationFailure{Error::kResourceLimit, witness.Get()};
          if (failure == CellEvaluationError::kWorkLimit) throw EvaluationFailure{Error::kWorkLimit, witness.Get()};
          if (rejected && *rejected < declarations.size() && declarations[*rejected].store.value < graph.ops.size())
            witness.Edit().location = OperationLocation(graph, declarations[*rejected].store);
          throw EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
        }
      }
      auto owned = std::make_shared<CellEvaluation>(std::move(cells));
      prepared_cells = std::move(owned);
    }
    if (has_cells) plan.cells = prepared_cells;
    Require(declarations.empty() || plan.cells, Error::kInvalidGraph);
    if (has_phi) {
      auto copies = flow == EvaluationFlow::kNormal ? BuildPhiCopies(graph)
          : BuildPhasedPhiCopies(graph, plan.holes ? PhiDomain::kHoleTransport : PhiDomain::kLanguage,
              plan.for_in ? &*plan.for_in : nullptr,
              plan.for_of ? std::span<const ForOfUseDisposition>(plan.for_of->uses) : std::span<const ForOfUseDisposition>{},
              catch_bindings);
      auto* phis = std::get_if<PhiCopies>(&copies);
      if (!phis) {
        const auto error = std::get<PhiCopyError>(copies);
        if (error == PhiCopyError::kResourceLimit) return Error::kResourceLimit;
        if (error == PhiCopyError::kWorkLimit) return Error::kWorkLimit;
        return Error::kLivePhi;
      }
      plan.phis = std::move(*phis);
      if (flow == EvaluationFlow::kPhased) {
        const auto projection = plan.for_of ? ExceptionCopyProjection::kForOfProtocol :
            ExceptionCopyProjection::kOriginal;
        auto staged = BuildExceptionCopies(graph, *plan.phis, plan.for_of ? std::span<const ForOfUseDisposition>(plan.for_of->uses) : std::span<const ForOfUseDisposition>{},projection);
        if (const auto* error = std::get_if<ExceptionCopyError>(&staged)) {
          if (*error == ExceptionCopyError::kResourceLimit) return Error::kResourceLimit;
          if (*error == ExceptionCopyError::kWorkLimit) return Error::kWorkLimit;
          return Error::kLivePhi;
        }
        plan.exceptions = std::get<ExceptionCopies>(std::move(staged));
      }
    }
    plan.operations.resize(graph.ops.size());
    // Classify only standalone checks. Keep the original graph and the
    // full incoming phi schedule, including every observable producer.
    if (!plan.cells && graph.phases.empty() && plan.phis) {
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        if (!analysis::IsValueOperation<analysis::ValueGuard>(graph.ops[i].operation) ||
            (!module_index.peers.empty() && module_index.peers[i])) continue;
        if (CanElideEvaluation(graph, plan, {static_cast<std::uint32_t>(i)}))
          plan.operations[i].kind = EvaluationKind::kElidedPure;
      }
    }
    if (plan.cells) {
      // Classify proved nonthrowing cell checks before literal/corridor planning.
      // Phased initialization uses completed-store facts, including catch paths.
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        if (!GuardedPeer(plan, {static_cast<std::uint32_t>(i)}) && IsInitializedCellGuard(graph, *plan.cells, analysis::OpId{static_cast<std::uint32_t>(i)}))
          plan.operations[i].kind = EvaluationKind::kCellGuard;
      }
    }
    if (flow == EvaluationFlow::kPhased || plan.cells) {
      // IR simplification cannot erase reads whose initialization is proved
      // only by the source cell plan. Preserve exact input correspondence.
      const auto live = ElidePureEvaluations(graph, plan);
      if (const auto* error = std::get_if<EvaluationFailure>(&live)) return *error;
    }
    // Copy identity belongs to the source projection in either flow. Exact
    // imports retain transport anchors; simplification is an optimization,
    // never a prerequisite for assigning one computation its original site.
    const auto aliases = BuildEvaluationAliases(graph, plan, nullptr, snapshot_aliases,
        phased_dominators.Get());
    if (const auto* error = std::get_if<EvaluationFailure>(&aliases)) return *error;
    std::optional<ArrayInitializationPlan> arrays;
    std::pmr::vector<std::optional<analysis::OpId>> literal_projection{&scratch};
    const auto member_owners = EvaluationMemberOwners(plan);
    if (has_template) {
      auto proof = std::make_shared<TemplateConstructions>(BuildTemplateConstructions(graph, plan.aliases, array_source.contract));
      plan.templates = std::move(proof);
    }
    if (literal_retry) plan.indexed_array_trial = literal_retry->indexed_array_trial;
    const bool construct_arrays = plan.indexed_array_trial || has_spread || (has_length_write &&
        [&] {
          for (std::size_t i = 0; i < graph.ops.size(); ++i) {
            const auto& op = graph.ops[i];
            if (op.life != analysis::ValueLife::kLive ||
                !analysis::IsValueOperation<analysis::ValueOwnWrite>(op.operation) ||
                ArrayLengthOperation(op, array_source.constants.operations[i], array_source.names) !=
                    ArrayLengthAccess::kWrite) continue;
            const auto base = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value].operand);
            const auto* value = std::get_if<analysis::ValueId>(&base);
            const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
            if (result && analysis::IsValueOperation<analysis::ValueArrayAllocation>(graph.ops[result->op.value].operation))
              return true;
          }
          return false;
        }());
    if (has_template || construct_arrays) {
      literal_projection.resize(graph.ops.size());
    }
    const auto project_literals = [&](std::span<const std::optional<analysis::OpId>> owners) {
      bool changed = false;
      for (std::size_t i = 0; i < literal_projection.size(); ++i) {
        auto owner = member_owners.empty() ? std::nullopt : member_owners[i];
        if (plan.templates && plan.templates->owners[i]) owner = plan.templates->owners[i];
        if (!owners.empty() && owners[i]) owner = owners[i];
        changed |= literal_projection[i] != owner;
        literal_projection[i] = owner;
      }
      return changed;
    };
    const auto build_fields = [&](std::span<const std::optional<std::uint32_t>> buffers) {
      const auto projected = literal_projection.empty() ? member_owners : std::span<const std::optional<analysis::OpId>>(literal_projection);
      EvaluationInputSite failure;
      auto built = flow == EvaluationFlow::kPhased ?
          BuildPhasedLiteralPlan(graph, plan, module_index.peers, projected, &failure, buffers) :
          BuildLiteralPlan(graph, module_index.peers, projected, plan.receiver_guards,
              plan.cells ? &*plan.cells : nullptr, &failure, plan.call_spread_contract, buffers);
      if (const auto* error = std::get_if<LiteralError>(&built)) {
        witness.Edit().plan_cause = *error;
        witness.Edit().input_check = failure.check;
        witness.Use(failure.use);
        witness.Edit().value = failure.value;
        if (failure.operation) witness.Edit().location = OperationLocation(graph, *failure.operation);
        const auto kind = *error == LiteralError::kResourceLimit ? Error::kResourceLimit :
            *error == LiteralError::kWorkLimit ? Error::kWorkLimit : Error::kUnsupportedOperation;
        throw EvaluationFailure{kind, witness.Get()};
      }
      plan.literals = std::get<LiteralPlan>(std::move(built));
    };
    if (construct_arrays) {
      EvaluationInputSite failure;
      const auto prepare_fields = [&](std::span<const std::optional<analysis::OpId>> owners,
          std::span<const std::optional<std::uint32_t>> buffers)
          -> const LiteralPlan& {
        project_literals(owners);
        build_fields(buffers);
        return *plan.literals;
      };
      const PrepareLiteralFields fields = std::cref(prepare_fields);
      auto built = BuildArrayInitializations(graph, array_source.contract, array_source.constants, array_source.names, &plan, &failure, fields);
      if (const auto* error = std::get_if<ArrayInitializationError>(&built)) {
        EvaluationEvidence evidence;
        evidence.plan_cause = *error;
        evidence.input_check = failure.check;
        evidence.use = failure.use;
        evidence.value = failure.value;
        if (failure.operation) evidence.location = OperationLocation(graph, *failure.operation);
        const auto kind = *error == ArrayInitializationError::kResourceLimit ? Error::kResourceLimit :
            *error == ArrayInitializationError::kWorkLimit ? Error::kWorkLimit : Error::kUnsupportedOperation;
        return EvaluationFailure{kind, evidence};
      }
      arrays = std::get<ArrayInitializationPlan>(std::move(built));
      if (project_literals(arrays->owners)) {
        // Discarded inactive array writes change the field proof's inputs.
        // Fresh array verification will check the replay against the final plan.
        plan.literals.reset();
      }
    } else if (has_template) {
      project_literals({});
    }
    if (has_definitions || construct_arrays) {
      if (!plan.literals) {
        // Buffered prefix lengths for staged definitions. The array proof
        // already owns these when spreads are present.
        std::vector<std::optional<std::uint32_t>> buffers;
        if (!arrays && array_source.constants.operations.size() == graph.ops.size() &&
            std::any_of(graph.ops.begin(), graph.ops.end(), [](const auto& op) {
              const auto* array = std::get_if<analysis::ValueArrayAllocation>(&op.operation);
              return op.life == analysis::ValueLife::kLive && array && array->literal;
            })) {
          auto counted = ArrayBufferCounts(graph, array_source.constants, array_source.names);
          if (auto* counts = std::get_if<std::vector<std::optional<std::uint32_t>>>(&counted)) buffers = std::move(*counts);
          else if (const auto error = std::get<ArrayInitializationError>(counted);
              error == ArrayInitializationError::kResourceLimit || error == ArrayInitializationError::kWorkLimit)
            return error == ArrayInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kWorkLimit;
        }
        build_fields(arrays ? std::span<const std::optional<std::uint32_t>>(arrays->metadata.buffers) : std::span(buffers));
      }
      plan.literals->arrays = std::move(arrays);
      if (plan.literals->arrays) {
        const auto& array_immediates = plan.literals->arrays->repeated_immediates;
        if (!array_immediates.empty()) {
          auto& repeated = plan.literals->repeated_immediates;
          auto& nested = plan.literals->nested;
          if (repeated.empty()) {
            repeated.resize(graph.ops.size());
          }
          if (nested.empty()) {
            nested.resize(graph.ops.size());
          }
          for (std::size_t i = 0; i < array_immediates.size(); ++i) {
            if (!array_immediates[i]) continue;
            repeated[i] = 1;
            nested[i].reset();
          }
        }
        // A sealed spread expression consumes its private cursor arguments.
        // Recompute source liveness before assigning roots and phi arms.
        const auto live = ElidePureEvaluations(graph, plan);
        if (const auto* error = std::get_if<EvaluationFailure>(&live)) return *error;
      }
      for (std::size_t i = 0; i < plan.literals->repeated_immediates.size(); ++i) {
        if (plan.literals->repeated_immediates[i]) plan.operations[i].kind = EvaluationKind::kElidedPure;
      }
      for (const auto& object : plan.literals->objects) {
        if (object.form == LiteralForm::kStatements) continue;
        if (flow == EvaluationFlow::kNormal) mark_literal(object.allocation.value);
        else pinned[object.allocation.value] = 1;
      }
      PinLiteralFieldOperands(graph, plan, pinned);
    }
    if (const auto* arrays = ArrayInitializations(plan)) {
      for (std::size_t i = 0; i < arrays->nested.size(); ++i) {
        if (arrays->nested[i]) {
          plan.operations[i] = {EvaluationKind::kNestedLiteral, arrays->nested[i], {}};
          if (const auto cell = ArrayCellPostfix(graph, plan, {static_cast<std::uint32_t>(i)})) {
            for (const auto part : {cell->load, cell->update, cell->store})
              plan.operations[part.value] = {EvaluationKind::kCellUpdate, {}, {}};
          }
        } else if (arrays->Mutation({static_cast<std::uint32_t>(i)}))
          plan.operations[i] = {EvaluationKind::kInitializer, {}, {}};
      }
      for (const auto& array : arrays->arrays) {
        // The verified private initialization is one native array expression.
        // Common use/reference and effect-order proofs select its consumer;
        // APPLY is not the only syntax that can consume that expression.
        // Preserve any enclosing literal's existing operand ownership pin.
        mark_literal(array.allocation.value);
      }
      for (const auto& item : arrays->steps) {
        plan.operations[item.operation.value] = {item.value ? EvaluationKind::kInitializer : EvaluationKind::kArrayCursor, {}, {}};
        if (item.value) {
          const auto operand = ResolveEvaluationOperand(plan, graph.uses[item.value->value].operand);
          if (const auto* value = std::get_if<analysis::ValueId>(&operand))
            if (const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin)) pinned[result->op.value] = 1;
        }
      }
    }
    if (plan.literals && !plan.literals->nested.empty()) {
      for (std::size_t i = 0; i < plan.literals->nested.size(); ++i) {
        if (plan.literals->nested[i])
          plan.operations[i] = {EvaluationKind::kNestedLiteral, plan.literals->nested[i], {}};
      }
    }
    const EvaluationSequence sequence(graph, plan);
    if (assignments) {
      BuildAssignmentValues(graph, plan, module_index.peers, sequence, rejected_assignments);
      // The availability proof and observation census have ended. Only
      // the two published use/producer columns survive into scheduling.
    }
    if (assignment_proposal && !plan.assignment_values.empty()) *assignment_proposal = AssignmentProposal::kPending;
    if (has_object_rest) {
      auto proof = BuildObjectRests(graph, plan);
      Require(!proof.entries.empty(), Error::kOwnership);
      auto retained = std::make_shared<ObjectRestPlan>(std::move(proof));
      plan.object_rest = std::move(retained);
      PinObjectRests(plan, pinned);
    }
    if (postfix) {
      BuildNumericUpdates(graph, plan);
    }
    if (postfix) {
      // Ark coerces a dynamic key after computing the RHS. Until the
      // native postfix replay can retain that ordering, keep the original
      // snapshots for updates feeding those values. Share one reverse walk
      // across all affected fields, stopping at separately placed phi inputs.
      std::vector<bool> late_inputs;
      if (flow == EvaluationFlow::kNormal && plan.literals && !plan.literals->late_computed_keys.empty()) {
        std::vector<analysis::OpId> pending;
        late_inputs.resize(graph.ops.size());
        const auto mark = [&](const analysis::OperandUse& use) {
          const auto operand = ResolveEvaluationOperand(plan, use.operand);
          const auto* value = std::get_if<analysis::ValueId>(&operand);
          const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
          if (!result || late_inputs[result->op.value]) return;
          late_inputs[result->op.value] = true;
          pending.push_back(result->op);
        };
        for (const auto id : plan.literals->definitions) {
          if (!HasLateComputedKey(&*plan.literals, id)) continue;
          const auto& field = graph.ops[id.value];
          for (const auto& use : std::span(graph.uses).subspan(field.first_use.value, field.use_count))
            if (use.role == analysis::OperandRole::kStoredValue) mark(use);
        }
        while (!pending.empty()) {
          const auto& op = graph.ops[pending.back().value];
          pending.pop_back();
          for (const auto& use : std::span(graph.uses).subspan(op.first_use.value, op.use_count)) mark(use);
        }
      }
      // Readers of each value through register copies: live uses by non-copy
      // owners, chained by the operand's alias root in use order (one pass).
      std::vector<std::optional<analysis::UseId>> readers, next_reader;
      std::optional<EffectOrder> numeric_order;
      if (flow == EvaluationFlow::kPhased) {
        auto built = BuildEffectOrder(graph);
        if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&built)) {
          if (*error == analysis::ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
          if (*error == analysis::ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
          return Error::kInvalidGraph;
        }
        numeric_order = std::get<EffectOrder>(std::move(built));
      }
      readers.resize(graph.values.size());
      next_reader.resize(graph.uses.size());
      for (std::size_t u = graph.uses.size(); u-- > 0;) {
        const auto& use = graph.uses[u];
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        const auto* value = std::get_if<analysis::ValueId>(&use.operand);
        if (use.life != analysis::ValueLife::kLive || !value ||
            (owner && plan.operations[owner->value].kind == EvaluationKind::kAlias)) continue;
        const auto root = plan.aliases.empty() ? *value : plan.aliases[value->value];
        next_reader[u] = readers[root.value]; readers[root.value] = analysis::UseId{static_cast<std::uint32_t>(u)};
      }
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const analysis::OpId inc{static_cast<std::uint32_t>(i)};
        const auto unset = [&](std::size_t id) {
          const auto kind = plan.operations[id].kind;
          if (kind != EvaluationKind::kRoot && kind != EvaluationKind::kRemoved) return false;
          if (!pinned[id]) return true;
          // A literal pin requires a stored result. A paired postfix already
          // supplies that storage through its private scratch. Keep the pin
          // for all other placements, including independent rest obligations.
          return id == i && PostfixSource(graph, plan, inc) && !IsObjectRestRetained(plan, inc);
        };
        const auto skipped = [&](analysis::OpId id) {
          return std::binary_search(postfix_skip.begin(), postfix_skip.end(), id,
              [](analysis::OpId a, analysis::OpId b) { return a.value < b.value; });
        };
        if (!unset(i) || skipped(inc) || (!late_inputs.empty() && late_inputs[i])) continue;
        if (const auto* unary = std::get_if<analysis::ValueUnary>(&graph.ops[i].operation);
            unary && unary->op == analysis::UnaryOperator::kToNumeric) {
          // `o.m(x++)` on a captured binding: the conversion becomes native
          // `x++`; its old value keeps exactly one later consumer.
          std::optional<analysis::UseId> write;
          if (numeric_order) {
            if (i >= plan.numeric_successors.size() || !plan.numeric_successors[i]) continue;
            const auto updated = *graph.ops[plan.numeric_successors[i]->value].result;
            write = readers[updated.value];
            if (!write || next_reader[write->value]) continue;
          }
          const auto cell = CellPostfixAt(graph, plan, inc, write);
          if (!cell || !unset(cell->load.value) || !unset(cell->update.value) || !unset(cell->store.value) ||
              skipped(cell->load) || skipped(cell->update) || skipped(cell->store)) continue;
          if (numeric_order) {
            const auto loaded = *graph.ops[cell->load.value].result;
            std::optional<analysis::UseId> visible_load;
            for (auto at = readers[loaded.value]; at; at = next_reader[at->value]) {
              const auto* owner = std::get_if<analysis::OpId>(&graph.uses[at->value].owner);
              if (owner && plan.operations[owner->value].kind == EvaluationKind::kCellGuard) continue;
              if (visible_load || *at != graph.ops[i].first_use) { visible_load.reset(); break; }
              visible_load = *at;
            }
            if (!visible_load) continue;
            const auto& order = *numeric_order;
            const auto must_follow = [&](analysis::OpId a, analysis::OpId b) {
              // Contract only events whose existing ownership proof discards
              // their source effect. Both original effect directions must
              // agree at each step, including through a protected corridor.
              while (const auto next = order->after[a.value]) {
                if (order->before[next->value] != EffectPredecessor{a}) return false;
                if (*next == b) return true;
                const auto kind = plan.operations[next->value].kind;
                if (kind != EvaluationKind::kCellGuard && kind != EvaluationKind::kElidedPure) return false;
                a = *next;
              }
              return false;
            };
            if (!must_follow(cell->load, cell->conversion) || !must_follow(cell->conversion, cell->update) ||
                !must_follow(cell->update, cell->store)) continue;
          }
          std::size_t others = 0; bool later = true;
          for (auto at = readers[graph.ops[i].result->value]; at; at = next_reader[at->value]) {
            const auto& use = graph.uses[at->value];
            const auto* owner = std::get_if<analysis::OpId>(&use.owner);
            if (owner && *owner == cell->update) continue;
            // The additional placement proof covers the old value as a
            // field operand. It cannot authorize unrelated iterator updates.
            if (!syntax.calls_with_arguments &&
                (!owner || use.role != analysis::OperandRole::kStoredValue ||
                 !plan.literals || !IsStagedLiteral(&*plan.literals, *owner))) later = false;
            ++others;
            // Normal evaluation can propose a cross-block use of the old
            // value. The enclosing operand interval must replay the full
            // update in order. A local use must already follow the store.
            later &= owner && (numeric_order ? numeric_order->Before(graph, cell->store,
                graph.ops[owner->value].block, graph.ops[owner->value].order) :
                (graph.ops[owner->value].block != graph.ops[i].block ||
                 graph.ops[owner->value].order > graph.ops[cell->store.value].order));
          }
          if (others != 1 || !later) continue;
          for (const auto part : {cell->load, cell->update, cell->store})
            plan.operations[part.value] = {EvaluationKind::kCellUpdate, {}, {}};
          plan.operations[cell->update.value].consumer = write;
          if (postfix_marked) *postfix_marked = true;
          continue;
        }
        if (!syntax.calls_with_arguments) continue;
        const auto source = PostfixSource(graph, plan, inc);
        if (!source || !unset(source->value)) continue;
        std::size_t others = 0; bool later = true; std::optional<analysis::UseId> consumer;
        for (auto at = readers[graph.ops[source->value].result->value]; at; at = next_reader[at->value]) {
          const auto& use = graph.uses[at->value];
          if (*at == graph.ops[i].first_use) continue;
          const auto* owner = std::get_if<analysis::OpId>(&use.owner);
          ++others;
          later &= owner && (numeric_order ? numeric_order->Before(graph, inc,
              graph.ops[owner->value].block, graph.ops[owner->value].order) :
              (graph.ops[owner->value].block != graph.ops[i].block || graph.ops[owner->value].order > graph.ops[i].order));
          if (owner) consumer = *at;
        }
        if (!later || others != 1 || !consumer) continue;
        const auto owner = std::get<analysis::OpId>(graph.uses[consumer->value].owner);
        const auto& call = graph.ops[owner.value];
        // Only local proposals have comparable operation ordinals. Across
        // blocks the operand interval must own the conversion, then recovery
        // checks dominance of the successful native write over new-value reads.
        if (!numeric_order && call.block == graph.ops[i].block) {
          for (auto at = readers[graph.ops[i].result->value]; at && later; at = next_reader[at->value]) {
            const auto* reader = std::get_if<analysis::OpId>(&graph.uses[at->value].owner);
            if (!reader || graph.ops[reader->value].block != call.block) continue;
            const auto order = graph.ops[reader->value].order;
            later = order > call.order || (order == call.order && at->value > consumer->value);
          }
        }
        if (later) {
          plan.operations[i] = {EvaluationKind::kPostfixUpdate, {}, {}};
          if (postfix_marked) *postfix_marked = true;
        }
      }
    }
    // The postfix proof uses these readers and effect order only to place
    // ownership on existing plan rows. Its temporary columns have expired.
    visible = IndexEvaluationUses(scratch, graph,plan,module_index,literal_allocations,EvaluationMemberOwners(plan),
        plan.cells ? &*plan.cells : nullptr,plan.receiver_guards);
    decltype(literal_allocations)(&scratch).swap(literal_allocations);
    const auto register_normal_inline = [&](analysis::OpId producer, analysis::UseId use) {
      if (plan.normal_expressions.empty()) {
        plan.normal_expressions.resize(graph.ops.size());
      }
      plan.normal_expressions[producer.value] = use;
    };
    std::pmr::vector<EffectInterval> groups(graph.ops.size(), EffectInterval{}, &scratch);
    // Normal eager scheduling already knows each expression's effect suffix.
    // A native field can own consecutive discarded expression roots between
    // its previous commit (or allocation) and its available RHS. Extend the
    // allocation's interval so the enclosing operand scheduler consumes it
    // at the exact call/assignment position.
    std::pmr::vector<std::optional<analysis::OpId>> field_owners{&scratch}, field_commits{&scratch};
    std::pmr::vector<std::uint8_t> blocked_fields{&scratch};
    std::pmr::vector<std::size_t> discarded_start{&scratch};
    std::pmr::vector<analysis::OpId> prefix_end{&scratch};
    std::pmr::vector<std::optional<analysis::UseId>> first_saved_arguments{&scratch};
    const auto index_prefix_ends = [&] {
      if (!prefix_end.empty()) return;
      discarded_start.resize(graph.ops.size() + 1);
      prefix_end.resize(graph.ops.size() + 1);
    };
    if (flow == EvaluationFlow::kNormal && plan.literals) {
      for (const auto& object : plan.literals->objects) {
        if (object.form != LiteralForm::kExpression || NestedLiteralUse(plan, object.allocation)) continue;
        if (field_owners.empty()) {
          field_owners.resize(graph.ops.size());
          field_commits.resize(graph.ops.size());
          blocked_fields.resize(graph.ops.size());
          index_prefix_ends();
        }
        field_commits[object.allocation.value] = plan.literals->definitions[object.first + object.count - 1];
        for (const auto field : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
          field_owners[field.value] = object.allocation;
        }
      }
    }
    std::optional<ReceiverArgumentUses> receiver_uses{std::in_place, graph, plan};
    std::size_t next_op = 0;
    for (std::size_t group = 0; group < sequence.Groups(); ++group) {
      const auto end = sequence.End(group);
      std::uint32_t serial = 0;
      std::uint32_t last_discarded = 0;
      std::uint32_t last_argument_effect = 0;
      std::optional<analysis::OpId> last_argument_store;
      std::size_t pending_reference_end = 0;
      for (auto cursor = next_op; cursor < end; ++cursor) {
        const auto index = sequence.At(cursor).value;
        witness.At(plan, {index}, EvaluationObligation::kPlan);
        const auto& op = graph.ops[index];
        if(op.life==analysis::ValueLife::kLive&&analysis::IsValueOperation<analysis::ValueConcurrentNotification>(op.operation)) {
          Require(plan.concurrent&&plan.concurrent->members[index],Error::kOwnership);
          plan.operations[index]={EvaluationKind::kConcurrentNotification,{},{}};++serial;continue;
        }
        if (ForOfOperation(plan,{static_cast<std::uint32_t>(index)})) {
          plan.operations[index]={EvaluationKind::kForOfEvent,{},{}};++serial;continue;
        }
        if (ForInOperation(plan, {static_cast<std::uint32_t>(index)})) {
          plan.operations[index] = {EvaluationKind::kForInEvent, {}, {}};
          // Ordered protocol boundary: never an elided effect or eager expression.
          ++serial; continue;
        }
        if(TemplateOwned(plan,{static_cast<std::uint32_t>(index)})){plan.operations[index]={EvaluationKind::kTemplateConstruction,{},{}};continue;}
        if (IsArrayInitialization(plan, {static_cast<std::uint32_t>(index)})) continue;
        if (ArrayOwnsStagedField(graph, plan, {static_cast<std::uint32_t>(index)})) {
          plan.operations[index] = {EvaluationKind::kInitializer, {}, {}};
          continue;
        }
        if (op.life != analysis::ValueLife::kLive ||
            plan.operations[index].kind == EvaluationKind::kElidedPure ||
            plan.operations[index].kind == EvaluationKind::kAlias ||
            PostfixConstituent(plan.operations[index].kind) ||
            plan.operations[index].kind == EvaluationKind::kNestedLiteral) continue;
        if (std::binary_search(plan.receiver_guards.begin(), plan.receiver_guards.end(), analysis::OpId{static_cast<std::uint32_t>(index)})) {
          plan.operations[index].kind = EvaluationKind::kReceiverGuard;
          continue;
        }
        if (const auto peer = GuardedPeer(plan, {static_cast<std::uint32_t>(index)})) {
          plan.operations[index] = GuardedInput(plan, {static_cast<std::uint32_t>(index)})
              ? OpEvaluation{EvaluationKind::kRoot, {}, TemporaryReason::kCrossRegionValue}
              : OpEvaluation{EvaluationKind::kGuardedCellRead, {}, {}};
          ++serial;
          continue;
        }
        if (plan.cells &&
            IsInitializedCellGuard(graph, *plan.cells, analysis::OpId{static_cast<std::uint32_t>(index)})) {
          plan.operations[index].kind = EvaluationKind::kCellGuard;
          continue;
        }
        if (IsEnvironmentState(op.operation)) {
          Require(bool(plan.cells), Error::kUnsupportedOperation);
          plan.operations[index].kind = EvaluationKind::kEnvironment;
          // An unconsumable serial event prevents ordered subtrees (including
          // function creation) from fusing across a push/pop/current-env site.
          // The independent verifier checks creation's final root epoch too.
          ++serial;
          continue;
        }
        if (analysis::IsValueOperation<analysis::ValueGuard>(op.operation) &&
            !module_index.peers.empty() && module_index.peers[index]) {
          plan.operations[index].kind = EvaluationKind::kModuleGuard;
          continue;
        }
        if (projected_op(index)) { plan.operations[index].kind = EvaluationKind::kMemberProjection; continue; }
        if (plan.class_projection.sendable_allocation == analysis::OpId{index} ||
            (plan.sendable_function_storage && plan.sendable_function_storage->head == analysis::OpId{index})) {
          plan.operations[index].kind = EvaluationKind::kModulePrologue;
          ++serial;
          continue;
        }
        const auto shape = DescribeMemberEvaluation(graph, op, plan.call_spread_contract);
        if (const auto error = CheckArgumentSnapshot(graph, op)) return *error;
        if (!shape) {
          witness.Edit().plan_cause = EvaluationShapeError::kMissingShape;
          throw EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
        }
        Require(op.use_count == shape->Count() && shape->expression == op.result.has_value(),
                Error::kInvalidGraph);
        EvaluationReads reads;
        Require(reads.Bind(graph, {static_cast<std::uint32_t>(index)}, *shape), Error::kInvalidGraph);
        auto& placement = plan.operations[index];
        if (!IsReceiverField(graph, op, plan.aliases) && !IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, {static_cast<std::uint32_t>(index)}) && IsLiteralDefinition(op.operation) && DynamicInstallation(graph, op) == MemberInstallation::kNone) {
          Require(plan.literals.has_value(), Error::kUnsupportedOperation);
          placement.kind = EvaluationKind::kInitializer;
          if (!field_owners.empty() && field_owners[index]) {
            const auto allocation = *field_owners[index];
            auto& group = groups[allocation.value];
            if (!blocked_fields[allocation.value] && group.count && group.end < serial && last_discarded == serial &&
                discarded_start[serial] <= group.end && sequence.Before(allocation, {index}) &&
                NormalLiteralPrefixField(op)) {
              auto& fields = plan.literal_fields;
              if (fields.commits.empty()) {
                fields.fields.resize(graph.ops.size());
                fields.prefix_fields.resize(graph.ops.size());
                fields.commits.resize(graph.ops.size());
              }
              const auto first = fields.prefixes.size();
              auto end = serial;
              while (end > group.end) {
                const auto root = prefix_end[end];
                const auto interval = groups[root.value];
                Require(interval.count && interval.end == end && interval.count <= end &&
                    !fields.prefix_fields[root.value], Error::kOwnership);
                fields.prefixes.push_back(root);
                end -= interval.count;
              }
              Require(end == group.end, Error::kOwnership);
              std::reverse(fields.prefixes.begin() + first, fields.prefixes.end());
              for (auto i = first; i < fields.prefixes.size(); ++i) {
                fields.prefix_fields[fields.prefixes[i].value] = analysis::OpId{index};
              }
              fields.fields[index] = {first, fields.prefixes.size() - first};
              fields.commits[allocation.value] = field_commits[allocation.value];
              group.count += serial - group.end;
              group.end = serial;
              last_discarded = 0;
            } else if (!group.count || group.end != serial || !sequence.Before(allocation, {index}))
              blocked_fields[allocation.value] = 1;
          }
          continue;
        }
        placement.kind = EvaluationKind::kRoot;
        const auto visible_uses = visible[index];
        placement.temporary = RootTemporaryReason(graph, plan, {index}, visible_uses);
        auto expected = serial;
        std::uint32_t effects = 0;
        // Class keys are source operands of the class, but their wire use is
        // the later member install. Keep that occurrence and consume each
        // complete conversion subtree using the ordinary suffix scheduler.
        const auto keys = flow == EvaluationFlow::kNormal ? class_keys.ForClass({index}) :
            std::span<const ClassKeyEvaluation>{};
        for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
          const auto id = it->conversion;
          const auto interval = groups[id.value];
          auto& child = plan.operations[id.value];
          witness.At(plan, id, EvaluationObligation::kProducerOwnership);
          witness.ExpectOperand(it->key, {index});
          Require(!pinned[id.value] && child.kind == EvaluationKind::kRoot &&
              sequence.Before(id, {index}) && interval.count && interval.count <= expected &&
              interval.end == expected, Error::kOrder);
          expected -= interval.count;
          effects += interval.count;
          child = {EvaluationKind::kInline, it->key, {}};
          // The original use can be in a later block even when its owning
          // source expression is already in this execution corridor.
          if (graph.ops[id.value].block != graph.ops[it->definition.value].block)
            register_normal_inline(id, it->key);
        }
        // Select a suffix of already-executed effects in reverse declared input
        // order. Call reference legality is a later proof. A rejected child
        // stays materialized at its original point.
        // Subtree intervals include inlined getters, so a pure parent cannot
        // carry a getter across an intervening write/call by accident.
        const auto own_operand = [&](analysis::UseId use) {
          const auto& occurrence = graph.uses[use.value];
          const auto result = EvaluationProducer(graph, plan, use);
          if (!result || visible[result->value].first != use || visible[result->value].multiple) return;
          if (pinned[result->value] || PostfixConstituent(plan.operations[result->value].kind)) return;
          if (shape->NeedsSnapshot(plan, {index}, occurrence.role)) return;
          if (PredicateSnapshot(graph, op, occurrence.operand)) return;
          const auto& producer = graph.ops[result->value];
          if (!sequence.Before(*result, {index})) return;
          const auto interval = groups[result->value];
          if (interval.count != 0 && interval.end != expected) return;
          Require(interval.count <= expected, Error::kInvalidGraph);
          expected -= interval.count;
          effects += interval.count;
          auto& child = plan.operations[result->value];
          witness.At(plan, *result, EvaluationObligation::kProducerOwnership);
          witness.ExpectOperand(use, {index});
          Require(child.kind == EvaluationKind::kRoot, Error::kOwnership);
          child = {EvaluationKind::kInline, use, {}};
          if (producer.block != op.block) register_normal_inline(*result, use);
        };
        std::optional<analysis::OpId> callee;
        // An explicit call reads the saved callee and receiver before its
        // arguments. A discarded expression may initialize those bindings.
        if (flow == EvaluationFlow::kNormal && plan.receiver_uses == ReceiverUses::kMemberReference &&
            last_argument_effect && NeedsMemberReference(graph, plan, {index}))
          callee = MemberProperty(graph, plan, {index});
        if (callee && !field_commits.empty()) {
          // Index the first direct argument read once, so repeated arguments
          // cannot trigger a fresh observation walk for the same saved value.
          for (auto ordinal = op.use_count; ordinal != 0; --ordinal) {

            const analysis::UseId use{op.first_use.value + ordinal - 1};
            if (!EagerCallArgument(op, graph.uses[use.value])) continue;
            if (const auto save = ArgumentLiteralSave(graph, plan, use)) {
              if (first_saved_arguments.empty())
                first_saved_arguments.resize(graph.ops.size());
              first_saved_arguments[save->value] = use;
            }
          }
        }
        std::optional<analysis::OpId> receiver_check;
        std::optional<analysis::UseId> receiver_argument;
        for (std::uint32_t ordinal = op.use_count; ordinal != 0; --ordinal) {
          const analysis::UseId use{op.first_use.value + ordinal - 1};
          const auto& occurrence = graph.uses[use.value];
          if (TemplateHidden(plan, use)) continue;
          if (const auto error = reads.Check(graph, occurrence, *shape, ordinal - 1)) return *error;
          if (InstallationFlag(graph, occurrence, plan.call_spread_contract)) continue;
          own_operand(use);
          if (!callee || !expected || !EagerCallArgument(op, occurrence)) continue;
          // The literal's own argument can save it at the suffix boundary
          // after later argument effects have been accounted for.
          const auto saved = first_saved_arguments.empty()
              ? std::nullopt : ArgumentLiteralSave(graph, plan, use);
          const bool first_save = saved && !first_saved_arguments.empty() &&
              first_saved_arguments[saved->value] == use;
          const auto at_save = [&](std::uint32_t end) {
            return first_save && groups[saved->value].count && groups[saved->value].end == end;
          };
          const auto prefix_at = [&](std::uint32_t end) {
            return at_save(end) ? *saved : prefix_end[end];
          };
          if (expected > last_argument_effect && !at_save(expected)) continue;
          // Extend the leading argument's prefix for a statement expression
          // and the snapshots around it. A save here cannot move behind a
          // read in an earlier argument. The ordinary discarded suffix still
          // applies to every argument.
          const bool first_argument = FirstEagerCallArgument(op, use);
          const bool statement_prefix = first_argument && last_argument_store &&
              groups[last_argument_store->value].end <= expected &&
              sequence.Before(*callee, *last_argument_store);
          const auto root = prefix_at(expected);
          if (groups[root.value].end != expected || !groups[root.value].count ||
              !sequence.Before(*callee, root) || !sequence.Before(root, {index})) continue;
          auto& prefixes = plan.argument_prefixes;
          const auto first = prefixes.roots.size();
          std::optional<analysis::OpId> later;
          while (expected && (expected <= last_argument_effect || at_save(expected))) {
            const auto prefix = prefix_at(expected);
            const auto interval = groups[prefix.value];
            if (interval.end != expected || !interval.count || !sequence.Before(*callee, prefix) ||
                !sequence.Before(prefix, {index}) || prefixes.Owns(prefix) || LiteralFieldPrefix(plan, prefix)) break;
            const auto receiver = lexical_receiver_checks.empty() ? std::nullopt :
                ReceiverArgumentLoad(graph, plan, prefix);
            if (receiver) {
              if (receiver_check != prefix) {
                receiver_check = prefix;
                receiver_argument = receiver_uses->First(*receiver, prefix);
              }
              if (receiver_argument != use) break;
              const auto load = groups[receiver->value];
              if (!load.count || load.end + interval.count != expected ||
                  !sequence.Before(*callee, *receiver) || !sequence.Before(*receiver, prefix) ||
                  prefixes.Owns(*receiver) || LiteralFieldPrefix(plan, *receiver)) break;
            } else if (!ArgumentWriteEffect(graph, plan, prefix) &&
                !(statement_prefix ? LinearArgumentEffect(graph.ops[prefix.value], plan.operations[prefix.value]) :
                         NormalDiscardedExpression(graph.ops[prefix.value], plan.operations[prefix.value])) &&
                !(at_save(expected) && ArgumentSnapshotReadsFollow(graph, plan, prefix, use)) &&
                !(later && ArgumentPrefixSnapshot(graph, plan, *later,
                    [&](analysis::OpId save) { return save == prefix; }) &&
                    ArgumentSnapshotReadsFollow(graph, plan, prefix, use))) break;
            if (prefixes.operands.empty()) {
              prefixes.operands.resize(graph.uses.size());
              prefixes.owners.resize(graph.ops.size());
            }
            const auto attach = [&](analysis::OpId root, std::uint32_t count) {
              Require(count <= expected, Error::kInvalidGraph);
              prefixes.owners[root.value] = use;
              prefixes.roots.push_back(root);
              expected -= count;
              effects += count;
            };
            attach(prefix, interval.count);
            if (receiver) attach(*receiver, groups[receiver->value].count);
            later = receiver.value_or(prefix);
          }
          if (prefixes.roots.size() != first) {
            const auto count = prefixes.roots.size() - first;
            std::reverse(prefixes.roots.begin() + first, prefixes.roots.end());
            prefixes.operands[use.value] = {first, count};
          }
        }
        if (sequence.Ordered(op)) {
          ++serial; ++effects;
          // Only a paired read owns the second original guard event. An
          // initialized read remains one effect; no synthetic guard epoch.
          if (analysis::IsValueOperation<analysis::ValueModuleRead>(op.operation) &&
              !module_index.peers.empty() && module_index.peers[index]) { ++serial; ++effects; }
        }
        groups[index] = {effects, effects ? serial : 0};
        if (flow != EvaluationFlow::kNormal || !effects) continue;
        if (plan.receiver_uses == ReceiverUses::kMemberReference &&
            visible_uses.first && !visible_uses.multiple &&
            (analysis::IsValueOperation<analysis::ValueNamedRead>(op.operation) ||
             analysis::IsValueOperation<analysis::ValuePropertyRead>(op.operation))) {
          const auto& use = graph.uses[visible_uses.first->value];
          if (use.role == analysis::OperandRole::kCallee) {
            const auto* call = std::get_if<analysis::OpId>(&use.owner);
            if (call && MemberProperty(graph, plan, *call) == analysis::OpId{index} &&
                sequence.Before({index}, *call))
              pending_reference_end = std::max(pending_reference_end, sequence.Position(*call));
          }
        }
        const bool discarded = NormalDiscardedExpression(op, placement);
        const bool argument_effect = cursor < pending_reference_end &&
            (LinearArgumentEffect(op, placement) ||
             ArgumentWriteEffect(graph, plan, {index}) ||
             (analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation) &&
              std::ranges::binary_search(lexical_receiver_checks, analysis::OpId{index}) &&
              ReceiverArgumentLoad(graph, plan, {index})));
        // Staged definitions still belong to their construction. A later
        // native literal projection can consume them at the field site, so
        // they cannot also supply a discarded prefix to a call or field.
        if ((field_commits.empty() || !field_commits[index]) && (discarded || argument_effect) &&
            !IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, {index})) {
          // A gap in the event clock, including a guard or environment
          // boundary, ends the discarded suffix even when no syntax is built.
          // A pure syntax parent can still own throwing operands.
          index_prefix_ends();
          Require(serial < prefix_end.size(), Error::kInvalidGraph);
          prefix_end[serial] = {index};
          last_argument_effect = serial;
          if (!op.result && !analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation))
            last_argument_store = analysis::OpId{index};
          if (discarded) {
            const auto start = serial - effects;
            discarded_start[serial] = last_discarded == start ? discarded_start[start] : start;
            last_discarded = serial;
          }
        }
      }
      next_op = end;
    }
    receiver_uses.reset();
    decltype(first_saved_arguments)(&scratch).swap(first_saved_arguments);

    decltype(groups)(&scratch).swap(groups);
    witness.Reset();
    Require(next_op == graph.ops.size(), Error::kInvalidGraph);
    if (flow == EvaluationFlow::kPhased) {
      plan.literal_arm_inputs =
          IndexLiteralArmInputs(graph, plan);
      for (std::size_t i = 0; i < plan.literal_arm_inputs.size(); ++i) {
        if (!plan.literal_arm_inputs[i]) continue;
        pinned[i] = 0;
        visible[i] = {plan.literal_arm_inputs[i], false};
        plan.operations[i] = {
            EvaluationKind::kPhiInput, plan.literal_arm_inputs[i], {}};
      }
    }
    if (plan.phis) {
      // Every producer uses the same original-edge ownership proof, including
      // checked module reads. Their TDZ event and catch staging remain part of
      // the independently verified pair, not a producer-specific root pin.
      const auto literal_ends = plan.literals ? IndexPhiLiteralEnds(graph, *plan.literals) :
          std::vector<std::optional<analysis::OpId>>{};
      const auto phi_inputs = IndexPhiExpressionInputs(graph, *plan.phis, module_index.peers,
          literal_ends, plan.aliases, &plan, exception_regions);
      for (std::size_t i = 0; i < phi_inputs.size(); ++i) {
        // The raw edge can own an expression only if source publication has
        // no other observation, including any native completion payload.
        if (!phi_inputs[i] || pinned[i] || visible[i].multiple || visible[i].first != phi_inputs[i]) continue;
        auto& placement = plan.operations[i];
        if (placement.kind != EvaluationKind::kRoot) continue;
        placement = {EvaluationKind::kPhiInput, phi_inputs[i], {}};
      }
    }
    if (flow == EvaluationFlow::kNormal) {
      // Establish native updates before provisional snapshots can borrow
      // their operands. Snapshot intervals then see the final Set owner.
      if (member_updates) BuildMemberUpdates(graph, plan);
      // Use-site assignments are independent of phi/predicate syntax. A later
      // logical LHS proof may supersede the provisional snapshot using the
      // original forest, without losing any other retained observation.
      witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
      BuildPredicateSnapshots(graph, plan, visible, &class_keys);
      const auto inputs = FindLogicalLeftInputs(graph, plan);
      for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (inputs[i] && !pinned[i])
          plan.operations[i] = {EvaluationKind::kLogicalLeft, inputs[i], {}};
      }
      CommitPredicateSnapshots(graph, plan, &class_keys);
      // Restore the failed allocation and other staged targets captured by
      // their first spread. A single reverse walk also covers nested targets.
      if (literal_retry && literal_retry->restore_allocation) {
        const auto allocation = *literal_retry->restore_allocation;
        std::vector<analysis::OpId> allocations;
        if (plan.operations[allocation.value].kind == EvaluationKind::kPredicateSnapshot)
          allocations.push_back(allocation);
        if (plan.literals) for (const auto& object : plan.literals->objects) {
          if (object.allocation == allocation || !object.requires_native || object.indexed_first ||
              object.form != LiteralForm::kStatements || !object.count) continue;
          const auto& placement = plan.operations[object.allocation.value];
          if (placement.kind != EvaluationKind::kPredicateSnapshot) continue;
          const auto first = plan.literals->definitions[object.first];
          const auto& op = graph.ops[first.value];
          if (std::holds_alternative<analysis::ValueCopyProperties>(op.operation) &&
              op.use_count && placement.consumer == op.first_use)
            allocations.push_back(object.allocation);
        }
        if (!allocations.empty()) RestoreSnapshotEvaluations(graph, plan, allocations, &class_keys);
      }
    }
    if (flow == EvaluationFlow::kPhased) {
      // Only guarded member calls split across phase blocks (`o.cb?.(v)`).
      witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
      BuildPredicateSnapshots(graph, plan, visible);
    }
    const ClosedPureOperands closed_operands{visible, pinned};
    std::vector<DiscardedSelection> discarded_selections;
    if (flow == EvaluationFlow::kNormal && (plan.phis || (plan.literals && !plan.literals->staged.empty()))) {
      witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
      discarded_selections = BuildLogicalValues(graph, plan, module_index.peers, class_keys, closed_operands);
    }
    if (flow == EvaluationFlow::kNormal) {
      // Closed pure values need no local storage merely because a block was
      // split or laid out backwards. Keep original single-use ownership and
      // the same source origin; this never moves a context read or effect.
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto use = closed_operands.Use(graph, plan, {static_cast<std::uint32_t>(i)});
        if (!use) continue;
        if (plan.closed_expressions.empty()) {
          plan.closed_expressions.resize(graph.ops.size());
        }
        plan.closed_expressions[i] = use;
        plan.operations[i] = {EvaluationKind::kInline, use, {}};
      }
    }
    if (flow == EvaluationFlow::kPhased) {
      const auto expressions = BuildPhaseExpressions(graph, plan, class_keys, lexical_receiver_checks);
      if (const auto* error = std::get_if<EvaluationFailure>(&expressions)) return *error;
      // Only argument prefixes outlive corridor scheduling. Its private
      // indexes and provisional expression partition have ended.
      {
        bool guarded_argument = false;
        {
          const auto selected = BuildPhaseSelectionOperands(graph, plan, guarded_argument,
              repeated_immediates);
          if (const auto* error = std::get_if<Error>(&selected)) {
            if (retryable) *retryable = true;
            return EvaluationFailure{*error, witness.Get()};
          }
          const auto& initial = std::get<InitialPhaseSelections>(selected);
          BuildInitialStagedOperands(graph, plan, initial);
          guarded_argument &= !plan.phase_selections.empty();
        }
        witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
        ComposePhaseExpressions(graph, plan);
        witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
        // A guarded suffix of an eager argument needs the checked composer
        // to replay the whole call, including the original earlier mutation.
        const bool checked_suffix = member_updates && !plan.phase_references.empty() &&
            std::any_of(plan.guarded_reads.begin(), plan.guarded_reads.end(), [&](const auto& pair) {
              const auto use = plan.phase_references[pair.read.value];
              if (!use) return false;
              const auto& occurrence = graph.uses[use->value];
              const auto* owner = std::get_if<analysis::OpId>(&occurrence.owner);
              return owner && occurrence.role == analysis::OperandRole::kArgument &&
                  !analysis::IsValueOperation<analysis::ValueInvoke>(graph.ops[owner->value].operation);
            });
        if (checked_suffix) BuildMemberUpdates(graph, plan);
        ComposeCheckedCalls(graph, plan);
        if (member_updates && !checked_suffix) BuildMemberUpdates(graph, plan);
        if (!MemberUpdates(plan).updates.empty()) {
          // A native update can supply an earlier operand of a selection
          // that could not consume its raw Get/Set during initial discovery.
          if (MemberUpdates(plan).revisit_argument_selections)
            RefreshPhaseSelectionExecutions(graph, plan, true);
          ComposePhaseExpressions(graph, plan);
        }
        const auto compose_references = [&](bool project_native_fields) {
          BuildComposedSelectionOperands(graph, plan);
          // Native fields can supply a complete operand of the enclosing
          // Reference. Publish their ordering before replay consumes it.
          if (project_native_fields) ComposeNativeLiteralFields(graph, plan);
          if (!ComposeNestedPhaseReferences(graph, plan, guarded_argument)) return false;
          BuildComposedSelectionOperands(graph, plan);
          return true;
        };
        // Close provable nested calls before a field forest retains their
        // separate callee and argument saves as statement prefixes.
        const bool composed_references = compose_references(true);
        const bool unplaced_fields = (!literal_retry || !literal_retry->separate_field_prefixes) &&
            BuildLiteralFieldForests(graph, plan);
        const auto compose_fields = [&] {
          BuildPhasedObjectOperands(graph, plan);
          if (!plan.literal_fields.objects.empty())
            RefreshPhaseSelectionExecutions(graph, plan, true);
          ComposePhaseExpressions(graph, plan);
        };
        const bool checked_fields = std::any_of(plan.checked_compositions.begin(), plan.checked_compositions.end(),
            [&](analysis::OpId root) {
              return IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, root);
            });
        const bool field_composition = !plan.literal_fields.objects.empty() || checked_fields;
        if (field_composition) {
          compose_fields();
          // New field ownership can expose another Reference interval.
          if (compose_references(false) && unplaced_fields) {
            BuildLiteralFieldForests(graph, plan);
            if (!plan.literal_fields.objects.empty()) {
              compose_fields();
              BuildComposedSelectionOperands(graph, plan);
            }
          }
        }
        // A later Reference or field proof may have closed additional RHSs.
        if (composed_references || field_composition) ComposeNativeLiteralFields(graph, plan);
        if (literal_retry && literal_retry->separate_field_prefixes &&
            plan.literals && !plan.phase_selections.empty() &&
            std::ranges::any_of(plan.literals->objects, needs_native_storage)) {
          // Calls and their guards can have sealed a conditional field
          // since the first pass. Publish only fully replayable intervals.
          RefreshSelectedObjects(graph, plan);
          BuildComposedSelectionOperands(graph, plan);
          ComposeNativeLiteralFields(graph, plan);
        }
        if (retain_arrays) {
          BuildRetainedLiteralCommits(graph, plan, visible, phased_dominators.Get());
          // A proved retained write removes its array from the native trial.
          // Retry only after that changed premise and where the final
          // storage check would otherwise refuse a pending construction.
          if (literal_retry && literal_retry->retained_native == RetainedNativeFields::kRetry &&
              !plan.retained_literal_definitions.empty() &&
              std::ranges::any_of(plan.literals->objects, [&](const ObjectInit& object) {
                return needs_native_storage(object);
              }))
            ComposeNativeLiteralFields(graph, plan);
        }
        try {
          plan.exception_emission = BuildExceptionCopyEmission(graph, plan);
        } catch (Error error) {
          if (retryable) *retryable = error == Error::kCatchState;
          throw;
        }
      }
      phased_dominators = {};
    }
    if (syntax.float_copy) {
      const auto normalized = BuildIntegerNaNs(graph, plan);
      if (const auto* error = std::get_if<EvaluationFailure>(&normalized)) return *error;
    }
    // VerifyAssignmentValues independently repeats this placement obligation.
    const auto assignment_placed = [&](std::size_t store, analysis::UseId consumer) {
      const auto& placement = plan.operations[store];
      return placement.kind == AssignmentResultKind(graph.uses[consumer.value]) &&
          placement.consumer == consumer && !placement.temporary;
    };
    for (std::size_t i = 0; i < plan.assignment_consumers.size(); ++i) {
      const auto consumer = plan.assignment_consumers[i];
      if (consumer && !assignment_placed(i, *consumer)) {
        if (unplaced_assignments) {
          // The attempt is already rejected. Reuse its assignment column to
          // carry exact exclusions, and retry only if some placements survived.
          bool has_placed = false;
          for (std::size_t store = 0; store < plan.assignment_consumers.size(); ++store) {
            auto& use = plan.assignment_consumers[store];
            if (use && assignment_placed(store, *use)) { use.reset(); has_placed = true; }
          }
          if (has_placed) *unplaced_assignments = std::move(plan.assignment_consumers);
        }
        if (assignment_proposal) *assignment_proposal = AssignmentProposal::kUnplaced;
        if (retryable) *retryable = true;
        return EvaluationFailure{Error::kOwnership, witness.Get()};
      }
    }
    // A proposed postfix must deliver its old value to the original operand.
    // Keep unplaced candidates until result saves have had a chance to prove
    // an expression crossing different exception snapshots.
    if (postfix_marked && *postfix_marked && postfix_unplaced) {
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const analysis::OpId id{static_cast<std::uint32_t>(i)};
        if (plan.operations[i].kind == EvaluationKind::kPostfixUpdate) {
          const auto source = PostfixSource(graph, plan, id);
          if (!source || plan.operations[source->value].kind != EvaluationKind::kInline) postfix_unplaced->push_back(id);
        } else if (const auto cell = CellPostfixAt(graph, plan, id);
            cell && plan.operations[cell->update.value].kind == EvaluationKind::kCellUpdate &&
            plan.operations[i].kind != EvaluationKind::kInline && !ArrayCellPostfix(graph, plan, id))
          postfix_unplaced->push_back(cell->update);
      }
    }
    if (flow == EvaluationFlow::kNormal && plan.literals) {
      BuildRetainedLiteralCommits(graph, plan, visible, nullptr, &class_keys, discarded_selections);
      std::vector<DiscardedSelection>{}.swap(discarded_selections);
      BuildLinearLiteralDefinitions(graph, plan);
    }
    if (plan.literals) {
      // Both flow domains have finished projecting native definitions.
      for (const auto& object : plan.literals->objects) {
        if (!needs_native_storage(object) || PrivateLiteralSteps(graph, plan, object)) continue;
        auto evidence = EvaluationAt(graph, plan, object.allocation, EvaluationObligation::kProjection);
        evidence.plan_cause = LiteralError::kDefinition;
        evidence.input_check = EvaluationInputCheck::kLiteralStagedStorage;
        if (literal_retry) literal_retry->native_after_retention = !plan.retained_literal_definitions.empty();
        if (literal_retry && !object.indexed_first &&
            plan.phase_selection_placement != PhaseSelectionPlacement::kStatements)
          literal_retry->pending_native_object = true;
        if (literal_retry && plan.exceptions) {
          for (const auto& slot : plan.exceptions->staging) {
            if (!slot) continue;
            literal_retry->uniform_catch = true;
            break;
          }
        }
        // A saved member lookup inside an unfinished spread RHS can
        // itself prevent the first publishable schedule. Collect demands
        // before discarding that attempt. PCs only nominate candidates:
        // placement still proves the full interval, receiver and catch state.
        if (literal_retry && !object.indexed_first && object.count &&
            flow == EvaluationFlow::kPhased && phased_prefixes == PhasePrefixDomain::kSelection &&
            plan.receiver_uses == ReceiverUses::kMemberReference &&
            plan.phase_selection_placement != PhaseSelectionPlacement::kStatements) {
          const auto pc = [&](analysis::OpId id) { return graph.origins[graph.ops[id.value].origin.value].pc; };
          const auto begin = pc(object.allocation);
          const auto end = pc(plan.literals->definitions[object.first + object.count - 1]);
          for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
            const analysis::OpId call{i};
            const auto& op = graph.ops[i];
            const auto* invoke = std::get_if<analysis::ValueInvoke>(&op.operation);
            if (!invoke || !invoke->arguments || op.life != analysis::ValueLife::kLive ||
                pc(call) <= begin || pc(call) >= end || !NeedsMemberReference(graph, plan, call)) continue;
            if (const auto property = MemberProperty(graph, plan, call);
                property && !PhasedMemberReferencePlaced(graph, plan, call, *property))
              literal_retry->field_calls.push_back(call);
          }
        }
        if (literal_retry && object.indexed_first && has_constants)
          literal_retry->failed_indexed = object.allocation;
        if (literal_retry && object.indexed_first && !plan.logical_values.empty()) {
          const auto fields = std::span(plan.literals->indexed_commits).subspan(*object.indexed_first, object.count - 1);
          for (const auto& field : fields) {
            const auto operand = ResolveEvaluationOperand(plan, graph.uses[field.value->value].operand);
            const auto* value = std::get_if<analysis::ValueId>(&operand);
            if (!value) continue;
            const auto branch = plan.logical_values[value->value];
            // A selected Phi may reach the private write through a verified
            // register copy. Its field still owns evaluation, so retaining an
            // earlier value must withdraw that selection just like a direct use.
            const auto* transport = std::get_if<analysis::OpResult>(&graph.values[value->value].origin);
            const bool owns_transport = transport && transport->op.value < plan.phase_transports.size() &&
                plan.phase_transports[transport->op.value] == field.value;
            const bool owns_selection = branch &&
                (!SavedSelection(plan, *value) || plan.operations[branch->value].consumer == field.value);
            if (!owns_transport && !owns_selection) continue;
            literal_retry->retain_indexed_selections = object.allocation;
            break;
          }
        }
        if (retryable) *retryable = true;
        return EvaluationFailure{Error::kUnsupportedOperation, evidence};
      }
    }
    // Normal allocation retries use logical values, never phase operands.
    if (flow == EvaluationFlow::kPhased && literal_retry && phased_prefixes == PhasePrefixDomain::kPredicate &&
        plan.phase_selection_placement != PhaseSelectionPlacement::kStatements && HasArraySelections(plan)) {
      // A private array names the exact input that must have a sealed
      // selection before its ordered span can be replayed. The expanded
      // domain can prove additional effects inside the original arms.
      std::optional<EvaluationFailure> pending;
      const bool check_bindings = plan.phis && plan.exceptions && !plan.exceptions->slots.empty();
      std::vector<std::uint8_t> pending_joins;
      std::vector<std::uint8_t> pending_arrays;
      const auto& arrays = *ArrayInitializations(plan);
      for (const auto& array : arrays.arrays) {
        for (const auto input : arrays.Selections(array)) {
          const auto value = SelectedArrayInput(plan, input);
          Require(value.has_value(), Error::kOwnership);
          const auto branch = plan.logical_values.empty() ? std::nullopt : plan.logical_values[value->value];
          const auto* selected = branch ? FindPhaseSelectionOperand(graph, plan, *branch) : nullptr;
          if (selected && selected->input == input) continue;
          if (!pending) {
            const auto consumer = std::get<analysis::OpId>(graph.uses[input.value].owner);
            auto evidence = EvaluationAt(graph, plan, consumer, EvaluationObligation::kProjection);
            evidence.input_check = EvaluationInputCheck::kArrayOperandUse;
            evidence.use = input;
            evidence.value = value;
            pending.emplace(Error::kOrder, evidence);
            if (check_bindings) pending_joins.resize(graph.blocks.size());
            if (check_bindings && !plan.exception_emission.groups.empty())
              pending_arrays.resize(graph.ops.size());
          }
          if (!check_bindings) continue;
          if (!pending_arrays.empty()) pending_arrays[array.allocation.value] = 1;
          if (const auto* phi = std::get_if<analysis::PhiDefinition>(&graph.values[value->value].origin))
            pending_joins[phi->block.value] = 1;
        }
      }
      if (pending) {
        // A normal edge copy can keep a selection as a statement. An
        // exceptional copy can require a separate save inside the literal.
        // Check binding reuse separately from grouping identical saves.
        if (check_bindings) {
          for (const auto& group : plan.exception_emission.groups) {
            if (!pending_arrays[group.root.value]) continue;
            pending_joins[group.handler.value] = 1;
            // A staged throw can block an arm even when none of its catch
            // bindings can be reused. Uniform staging must still prove the
            // same handler and saved values for the entire array interval.
            literal_retry->uniform_catch = true;
          }
          if (const auto* order = analysis::PhasedAvailabilityScope::Dominators(graph)) {
            auto bindings = IndexCatchPhiBindings(graph, plan, *order, CatchPhiBindings::kReuse);
            if (const auto* error = std::get_if<EvaluationFailure>(&bindings)) return *error;
            const auto& roots = std::get<std::vector<std::optional<analysis::ValueId>>>(bindings);
            for (std::uint32_t i = 0; !roots.empty() && i < roots.size(); ++i) {
              if (!roots[i] || plan.phis->IdentityRoot({i})) continue;
              const auto& phi = std::get<analysis::PhiDefinition>(graph.values[i].origin);
              if (!pending_joins[phi.block.value]) continue;
              literal_retry->array_catch_bindings = true;
              break;
            }
          }
        }
        literal_retry->expand_selection_domain = true;
        if (retryable) *retryable = true;
        return pending;
      }
    }
    return {};
  };
  try {
    if (const auto failure = assemble()) return *failure;
    if (postfix_unplaced && !postfix_unplaced->empty()) {
      if (flow == EvaluationFlow::kPhased && plan.exceptions && !plan.exceptions->slots.empty()) {
        auto finalized = FinishResultSavedEvaluation(graph, std::move(plan), for_of, exception_regions);
        if (const auto* error = std::get_if<EvaluationFailure>(&finalized)) return *error;
        plan = std::get<EvaluationPlan>(std::move(finalized));
        if (plan.result_saved) {
          // The finalizer independently verified every remaining postfix
          // and adopted a complete schedule. Do not replay it a second time.
          postfix_unplaced->clear();
          if (retryable) *retryable = true;
          return plan;
        }
      }
      witness.At(plan, postfix_unplaced->front(), EvaluationObligation::kPlan);
      witness.Edit().placement = plan.operations[postfix_unplaced->front().value].kind;
      return EvaluationFailure{Error::kOwnership, witness.Get()};
    }
    const auto checked = VerifyEvaluationForFlow(
        graph, plan, flow, for_of, exception_regions);
    if (const auto* error = std::get_if<EvaluationFailure>(&checked)) {
      // A selected array input can depend on an earlier conditional whose
      // throwing arm still requires a local save. Direct inputs were sealed,
      // so only the full span replay exposes the missing prefix. Rebuild
      // only for a save at that allocation. The new plan must independently
      // prove the same catch state and replay the complete ordered span.
      if (literal_retry && flow == EvaluationFlow::kPhased &&
          error->evaluation.input_check == EvaluationInputCheck::kArrayOperandUse) {
        for (const auto& group : plan.exception_emission.groups) {
          if (group.root != error->evaluation.location.operation) continue;
          literal_retry->uniform_catch = true;
          break;
        }
      }
      return *error;
    }
    if (retryable) *retryable = true;
    return plan;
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
std::variant<EvaluationPlan, EvaluationFailure> BuildEvaluation(
    const analysis::ValueProgram& graph, std::span<const DeferredCellInitialization> declarations,
    std::span<const MemberDefinitionSite> object_definitions, IncomingCells incoming, std::span<const FunctionBinding> functions,
    std::span<const ModuleEvaluation> modules, EvaluationFlow flow,
    std::span<const CellDemand> demands,
    std::span<const ClassInitializerCall> initializers,
    analysis::ClosureWrites closure_writes,
    std::span<const ClassDefinitionSite> definitions,
    std::span<const analysis::OpId> receiver_guards,
    std::span<const IncomingCell> entry_demands,
    const ClassSelfOrder* self_order,
    std::span<const ClassPrototypeRead> prototype_reads,
    ArraySourceInput array_source,
    std::span<const analysis::GuardedRead> guarded = {},
    const ForOfEvaluationInput* for_of = nullptr,
    const DerivedNativeProtocol* derived = nullptr,
    PhasePrefixDomain phased_prefixes = PhasePrefixDomain::kPredicate,
    PhaseSelectionDomain selection_placement = PhaseSelectionPlacement::kExpression,
    ExceptionStageDomain staging = ExceptionStageDomain::kOriginal,
    bool* retryable = nullptr,
    std::span<const CellStorage> binding_demands = {},
    std::span<const std::optional<analysis::ValueId>> snapshot_aliases = {},
    EvaluationPlan::CellCoverage cell_coverage = EvaluationPlan::CellCoverage::kAccesses,
    ReceiverUses receiver_uses = ReceiverUses::kMemberReference,
    const analysis::ExceptionRegions* exception_regions = nullptr,
    std::shared_ptr<const ForOfEvaluationPlan>* iterator_proof = nullptr,
    const std::shared_ptr<const analysis::ValueEnvironments>& sendable_environments = {},
    ClassStorageSource class_storage = ClassStorageSource::kExplicit,
    CatchPhiBindings catch_bindings = CatchPhiBindings::kPreserve,
    LiteralProjectionRetry* literal_retry = nullptr, const EvaluationClassInput& class_input = {},
    std::span<const analysis::OpId> repeated_immediates = {},
    std::span<const analysis::OpId> lexical_receiver_checks = {},
    std::shared_ptr<const CellEvaluation>* shared_cells = nullptr,
    const EvaluationSyntaxChoices* preferred_syntax = nullptr,
    std::optional<EvaluationSyntaxChoices>* settled_syntax = nullptr,
    EvaluationInputFacts* shared_input = nullptr) {
  std::shared_ptr<const CellEvaluation> local_cells;
  auto& prepared_cells = shared_cells ? *shared_cells : local_cells;
  EvaluationInputFacts local_input;
  auto& input = shared_input ? *shared_input : local_input;
  if (!input.syntax) {
    EvaluationSyntaxCensus census;
    for (const auto& op : graph.ops) {
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto shape = DescribeEvaluation(op.operation);
      // These facts depend only on live operations. Reuse them across
      // assignment, postfix, literal and exception placement attempts.
      census.writes |= shape && shape->assignment_result.has_value();
      census.arguments |= shape && shape->NeedsArgumentFrame();
      census.object_rest |= analysis::IsValueOperation<analysis::ValueObjectRest>(op.operation);
      census.array_spread |= analysis::IsValueOperation<analysis::ValueArraySpread>(op.operation);
      if (!census.cells) census.cells = NeedsCellEvaluation(op.operation);
      const auto* call = std::get_if<analysis::ValueInvoke>(&op.operation);
      census.calls_with_arguments |= call && call->arguments != 0;
      census.explicit_receiver |= call && call->receiver == analysis::InvokeReceiver::kExplicit;
      census.member_write |= std::holds_alternative<analysis::ValueNamedWrite>(op.operation) ||
                             std::holds_alternative<analysis::ValuePropertyWrite>(op.operation);
      if (!census.float_copy && std::holds_alternative<analysis::ValueCopy>(op.operation) &&
          op.use_count == 1 && op.first_use.value < graph.uses.size())
        census.float_copy = std::holds_alternative<analysis::Float64Bits>(graph.uses[op.first_use.value].operand);
      // The attempt proves the actual alias-resolved numeric update pairs.
      if (const auto* unary = std::get_if<analysis::ValueUnary>(&op.operation)) {
        census.conversions |= unary->op == analysis::UnaryOperator::kToNumeric;
        census.numeric_updates |= unary->op == analysis::UnaryOperator::kIncrement ||
                                  unary->op == analysis::UnaryOperator::kDecrement;
      }
    }
    input.syntax.emplace(census);
  }
  // Drop a proved-unplaceable assignment before retrying unrelated updates.
  const auto& syntax = *input.syntax;
  bool assignments = syntax.writes;
  const bool postfix = syntax.conversions && syntax.numeric_updates &&
      (syntax.calls_with_arguments || !object_definitions.empty());
  auto assignment_proposal = AssignmentProposal::kNone;
  bool marked = false;
  bool can_retry = false;
  std::vector<analysis::OpId> unplaced;
  bool retried_assignments = preferred_syntax != nullptr;
  const auto attempt = [&](bool try_postfix, std::span<const analysis::OpId> skip_postfixes,
                           std::vector<analysis::OpId>* unplaced_postfixes) {
    const auto build = [&](std::span<const std::optional<analysis::UseId>> skip,
                          std::vector<std::optional<analysis::UseId>>* rejected) {
      return BuildEvaluationAttempt(
          graph, declarations, object_definitions, incoming, functions, modules, flow,
          prepared_cells, input, demands, initializers, closure_writes, definitions, receiver_guards,
          entry_demands, binding_demands, self_order, prototype_reads, array_source, assignments,
          &assignment_proposal, guarded, for_of, derived, phased_prefixes, selection_placement, staging,
          &can_retry, try_postfix, try_postfix ? &marked : nullptr, skip_postfixes, unplaced_postfixes,
          snapshot_aliases, cell_coverage, receiver_uses, exception_regions, iterator_proof, sendable_environments,
          class_storage, catch_bindings, literal_retry, class_input, repeated_immediates, skip, rejected,
          lexical_receiver_checks);
    };
    std::vector<std::optional<analysis::UseId>> rejected;
    auto result = build({}, retried_assignments ? nullptr : &rejected);
    if (rejected.empty() || !can_retry) return result;
    retried_assignments = true;
    const bool original_marked = marked;
    assignment_proposal = AssignmentProposal::kNone;
    marked = false;
    auto selective = build(rejected, nullptr);
    if (std::holds_alternative<EvaluationPlan>(selective)) {
      return selective;
    }
    assignment_proposal = AssignmentProposal::kUnplaced;
    marked = original_marked;
    if (unplaced_postfixes) unplaced_postfixes->clear();
    if (literal_retry) literal_retry->ResetEvidence();
    return result;
  };
  if (preferred_syntax) {
    // Try only the settled optional syntax. An expanded plan must still
    // validate its own ownership, argument order and exception correspondence.
    assignments &= preferred_syntax->assignments;
    auto result = attempt(postfix && preferred_syntax->postfix, preferred_syntax->excluded_updates, nullptr);
    return result;
  }
  bool tried_postfix = postfix;
  auto result = attempt(postfix, {}, &unplaced);
  for (bool selected_postfixes = false; std::holds_alternative<EvaluationFailure>(result) && marked;) {
    const auto error = std::get<EvaluationFailure>(result);
    if (error == Error::kResourceLimit || error == Error::kWorkLimit) {
      if (retryable) *retryable = can_retry;
      return result;
    }
    const bool discard_assignments = assignments && assignment_proposal == AssignmentProposal::kUnplaced;
    if (discard_assignments) assignments = false;
    assignment_proposal = AssignmentProposal::kNone;
    marked = false;
    // Updates whose old values could not be placed can be excluded once.
    // Keep that exclusion if a subsequent attempt removes assignments.
    const bool discard_unplaced_postfixes = !discard_assignments && !selected_postfixes &&
        (error.evaluation.placement == EvaluationKind::kPostfixUpdate ||
         error.evaluation.placement == EvaluationKind::kCellUpdate) &&
        error.evaluation.location.operation.has_value();
    if (discard_unplaced_postfixes) {
      if (unplaced.empty()) unplaced.push_back(*error.evaluation.location.operation);
      std::sort(unplaced.begin(), unplaced.end(), [](analysis::OpId a, analysis::OpId b) { return a.value < b.value; });
      selected_postfixes = true;
    }
    const bool retry_postfixes = discard_assignments || discard_unplaced_postfixes;
    tried_postfix = retry_postfixes;
    result = attempt(retry_postfixes,
        retry_postfixes && selected_postfixes ? std::span<const analysis::OpId>(unplaced) : std::span<const analysis::OpId>{},
        retry_postfixes && !selected_postfixes ? &unplaced : nullptr);
    if (!retry_postfixes) break;
  }
  if (auto* plan = std::get_if<EvaluationPlan>(&result)) {
    if (retryable) *retryable = true;
    if (settled_syntax && ((syntax.writes && !assignments) ||
        (postfix && (!tried_postfix || !unplaced.empty()))))
      settled_syntax->emplace(assignments, tried_postfix, std::move(unplaced));
    return result;
  }
  if (retryable) *retryable = can_retry;
  const auto error = std::get<EvaluationFailure>(result);
  if (assignment_proposal == AssignmentProposal::kNone || error == Error::kResourceLimit || error == Error::kWorkLimit)
    return result;
  auto fallback = BuildEvaluationAttempt(
      graph, declarations, object_definitions, incoming, functions, modules, flow,
      prepared_cells, input, demands, initializers, closure_writes, definitions, receiver_guards,
      entry_demands, binding_demands, self_order, prototype_reads, array_source, false, nullptr,
      guarded, for_of, derived, phased_prefixes, selection_placement, staging, &can_retry,
      false, nullptr, {}, nullptr, snapshot_aliases, cell_coverage, receiver_uses, exception_regions, iterator_proof,
      sendable_environments, class_storage, catch_bindings, literal_retry, class_input, repeated_immediates, {},
      nullptr, lexical_receiver_checks);
  if (retryable) *retryable = can_retry;
  if (std::holds_alternative<EvaluationPlan>(fallback)) {
    if (settled_syntax) settled_syntax->emplace(false, false, std::vector<analysis::OpId>{});
  }
  return fallback;
}
std::variant<EvaluationPlan, EvaluationFailure> FinishResultSavedEvaluation(
    const analysis::ValueProgram& graph, EvaluationPlan plan,
    const ForOfEvaluationInput* for_of, const analysis::ExceptionRegions* exception_regions) {
  if (plan.result_saved) return plan;
  const auto pending_reference = [&]() {
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const analysis::OpId call{static_cast<std::uint32_t>(i)};
      if (NeedsMemberReference(graph, plan, call))
        if (const auto property = MemberProperty(graph, plan, call);
            property && !MemberReferenceInline(graph, plan, call, *property)) return true;
    }
    return false;
  };
  if (!pending_reference()) return plan;
  const auto restore = [&] {
    if (plan.result_saved) {
      plan.operations = std::move(plan.result_saved->original);
      plan.result_saved.reset();
    }
  };
  try {
    SavedLiteralFieldPrefixes fields(plan.literal_fields);
    // VerifyPhasedValueFlow's imported ABI has its invocation at block zero.
    // Arbitrarily numbered explicit proposals supply their entry separately.
    constexpr analysis::WorkBlockId kImportedEntry{};
    {
      const auto stages = BuildExceptionResultStages(graph, plan, kImportedEntry, for_of);
      const auto proposal = PlanResultSavedExpressions(graph, plan, stages);
      if (!proposal.roots.empty()) ApplyResultSavedExpressions(graph, plan, stages, proposal);
    }
    if (plan.result_saved) {
      fields.Absorb(plan);
      // The published plan retains only its checked schedule. The proposal
      // and its proof scratch have gone out of scope before full replay.
      bool adopted = false;
      const bool transfers_prefix = !plan.phase_prefixes.empty() &&
          std::ranges::any_of(plan.result_saved->composition.operands, [&](const auto& operand) {
            return plan.phase_prefixes[operand.producer.value].has_value();
          });
      if (plan.phase_selection_placement != PhaseSelectionPlacement::kStatements &&
          (transfers_prefix || pending_reference())) {
        const auto try_publication = [&](auto attempt, bool require_unplaced_reference = false) {
          bool published = false;
          try {
            published = (!require_unplaced_reference || pending_reference()) &&
                attempt();
          } catch (const EvaluationFailure&) {
          } catch (Error) {
          } catch (TreeStructureError) {
          }
          return published;
        };
        SavedSelectionExposure exposure;
        const auto select = [&]() {
          return TryResultSavedSelections(graph, plan, for_of, exception_regions,
              SavedSelectionReplay::kDiscover, exposure);
        };
        const auto extend = [&]() {
          return ExtendResultSavedSelections(graph, plan, for_of, exception_regions, exposure);
        };
        plan.result_saved->selection_prefixes = true;
        adopted = try_publication(select);
        if (!adopted && transfers_prefix) {
          // A failed new selection must not discard the independently
          // provable saved-result composition and its prefix transfers.
          adopted = try_publication([&]() {
            return TryResultSavedSelections(graph, plan, for_of, exception_regions,
                SavedSelectionReplay::kPublished, exposure);
          });
        }
        plan.result_saved->selection_prefixes = adopted;
        // Recheck newly available argument intervals once. A rejected
        // extension keeps the already verified selection and save plan.
        if (adopted && try_publication(extend)) {
          // A retained argument can now contain a complete saved call.
          // Rediscover prefixes only after that new interval was verified.
          try_publication(select, /*require_unplaced_reference=*/true);
        }
      }
      if (!adopted) {
        const auto verified = VerifyPhasedEvaluationPlan(graph, plan, for_of, exception_regions);
        if (const auto* failure = std::get_if<EvaluationFailure>(&verified)) throw *failure;
      }
    }
    fields.Accept();
    return plan;
  } catch (const EvaluationFailure& failure) {
    restore();
    if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return failure;
  } catch (Error error) {
    restore(); if (error == Error::kResourceLimit || error == Error::kWorkLimit) return error;
  } catch (TreeStructureError error) {
    restore();
    if (error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
    if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
  return plan;
}
}  // namespace
std::variant<EvaluationPlan, EvaluationFailure> BuildEvaluationPlan(
    const analysis::ValueProgram& graph,
    IncomingCells incoming, std::span<const FunctionBinding> functions,
    std::span<const ModuleEvaluation> modules,
    std::span<const CellDemand> demands,
    std::span<const ClassInitializerCall> initializers,
    analysis::ClosureWrites closure_writes,
    std::span<const ClassDefinitionSite> definitions,
    std::span<const analysis::OpId> receiver_guards,
    std::span<const IncomingCell> entry_demands,
    const ClassSelfOrder* self_order,
    std::span<const ClassPrototypeRead> prototype_reads,
    ArraySourceInput arrays, const DerivedNativeProtocol* derived,
    std::span<const DeferredCellInitialization> declarations,
    std::span<const MemberDefinitionSite> object_definitions,
    std::span<const CellStorage> binding_demands,
    EvaluationPlan::CellCoverage cell_coverage, ReceiverUses receiver_uses,
    const EvaluationClassInput& class_input, std::span<const analysis::OpId> lexical_receiver_checks) {
  const MethodPerformanceScope performance(MethodPhase::kEvaluation);
  // An enclosing method may already own the use-list proof. Standalone
  // callers also share it with retries and the independent plan verifier.
  const analysis::EnsureMethodAnalysis method_analysis(graph);
  const auto build = [&](PhaseSelectionDomain domain, LiteralProjectionRetry* proposal = nullptr) {
    return BuildEvaluation(
        graph, declarations, object_definitions, incoming, functions, modules, EvaluationFlow::kNormal,
        demands, initializers, closure_writes, definitions, receiver_guards,
        entry_demands, self_order, prototype_reads, arrays, {}, nullptr, derived, PhasePrefixDomain::kPredicate,
        domain, ExceptionStageDomain::kOriginal, nullptr, binding_demands,
        {}, cell_coverage, receiver_uses, nullptr, nullptr, {}, ClassStorageSource::kExplicit,
        CatchPhiBindings::kPreserve, proposal, class_input, {}, lexical_receiver_checks);
  };
  auto result = build(PhaseSelectionPlacement::kExpression);
  const auto* failure = std::get_if<EvaluationFailure>(&result);
  if (failure && failure->evaluation.input_check == EvaluationInputCheck::kLiteralStagedStorage &&
      failure->evaluation.placement == EvaluationKind::kPredicateSnapshot &&
      failure->evaluation.location.operation && failure->evaluation.location.operation->value < graph.ops.size()) {
    LiteralProjectionRetry proposal;
    proposal.restore_allocation = failure->evaluation.location.operation;
    auto restored = build(PhaseSelectionPlacement::kExpression, &proposal);
    if (const auto* error = std::get_if<EvaluationFailure>(&restored);
        error && error->kind != Error::kWorkLimit && error->kind != Error::kResourceLimit) return result;
    return restored;
  }
  if (!failure || failure->kind != EvaluationError::kOwnership ||
      failure->evaluation.obligation != EvaluationObligation::kLogicalInput ||
      failure->evaluation.selection_exit != SelectionExitReason::kPhiUse ||
      !failure->evaluation.location.operation || !failure->evaluation.selection_edge) return result;
  // A tentative child was forwarded into a phi whose enclosing expression
  // did not survive replay. Rebuild from the untouched graph and preserve
  // its physical incoming copy. Never patch a verified consumer in place.
  PhaseSelectionDomain retained{PhaseSelectionPlacement::kExpression};
  retained.retain_branch = failure->evaluation.location.operation;
  auto retry = build(retained);
  if (const auto* refused = std::get_if<EvaluationFailure>(&retry);
      refused && refused->kind != EvaluationError::kWorkLimit &&
      refused->kind != EvaluationError::kResourceLimit) return result;
  return retry;
}
std::variant<EvaluationPlan, EvaluationFailure> BuildPhasedEvaluationPlan(
    const analysis::ValueProgram& graph, IncomingCells incoming,
    std::span<const FunctionBinding> functions, std::span<const ModuleEvaluation> modules, std::span<const CellDemand> demands,
    std::span<const ClassInitializerCall> initializers, analysis::ClosureWrites closure_writes, ArraySourceInput arrays, std::span<const analysis::GuardedRead> guarded, const ForOfEvaluationInput* for_of,
    const ClassSelfOrder* self_order, std::span<const ClassDefinitionSite> definitions,
    std::span<const DeferredCellInitialization> declarations,
    std::span<const MemberDefinitionSite> object_definitions,
    std::span<const analysis::OpId> receiver_guards,
    PhaseSelectionDomain selection_placement, EvaluationPlan::CellCoverage cell_coverage, ReceiverUses receiver_uses,
    const analysis::ExceptionRegions* exception_regions,
    const std::shared_ptr<const analysis::ValueEnvironments>& sendable_environments,
    ClassStorageSource class_storage, const DerivedNativeProtocol* derived,
    std::span<const analysis::OpId> lexical_receiver_checks, std::span<const IncomingCell> entry_demands,
    EvaluationClassInput class_input) {
  const MethodPerformanceScope performance(MethodPhase::kEvaluation);
  // An enclosing method may already own the use-list proof. Standalone
  // callers also share it with retries and the independent plan verifier.
  const analysis::EnsureMethodAnalysis method_analysis(graph);
  const analysis::PhasedAvailabilityScope availability(graph);
  const ScopedExceptionLayout catch_layout(graph, exception_regions);
  const ScopedForInPlan enumeration(graph);
  std::shared_ptr<const ForOfEvaluationPlan> iterator_proof;
  // All retry lanes in this call use the same graph, entry/capture demands,
  // closure writes, and deferred declarations. Each plan still verifies
  // how its distinct schedule consumes those facts.
  std::shared_ptr<const CellEvaluation> prepared_cells;
  std::optional<EvaluationSyntaxChoices> settled_syntax;
  EvaluationInputFacts checked_input;
  const auto member_references_inline = [&](const EvaluationPlan& plan) {
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      const analysis::OpId call{i};
      if (!NeedsMemberReference(graph, plan, call)) continue;
      if (const auto property = MemberProperty(graph, plan, call);
          property && !MemberReferenceInline(graph, plan, call, *property)) return false;
    }
    return true;
  };
  const auto build_selected = [&](ExceptionStageDomain stages,
      std::span<const std::optional<analysis::ValueId>> snapshots,
      bool* exact = nullptr, CatchPhiBindings catch_bindings = CatchPhiBindings::kPreserve,
      LiteralProjectionRetry* literal_retry = nullptr, std::span<const analysis::OpId> repeats = {},
      std::optional<analysis::OpId> retain_indexed_selections = {},
      const EvaluationSyntaxChoices* preferred_syntax = nullptr,
      std::span<const analysis::OpId> eager_references = {},
      std::optional<analysis::OpId> retain_branch = {}) {
    auto placement = selection_placement;
    placement.retain_indexed_selections = retain_indexed_selections;
    placement.eager_references = eager_references;
    placement.retain_branch = retain_branch;
    return BuildEvaluation(graph, declarations, object_definitions, incoming, functions,
        modules, EvaluationFlow::kPhased, demands, initializers, closure_writes, definitions, receiver_guards,
        entry_demands, self_order, {}, arrays, guarded, for_of, derived, PhasePrefixDomain::kSelection, placement,
        stages, exact, {}, snapshots, cell_coverage, receiver_uses, exception_regions,
        &iterator_proof, sendable_environments, class_storage, catch_bindings, literal_retry, class_input, repeats,
        lexical_receiver_checks, &prepared_cells, preferred_syntax, nullptr, &checked_input);
  };
  if (selection_placement.implicit_save) {
    auto rebuilt = build_selected(ExceptionStageDomain::kUniform, selection_placement.catch_sources,
        nullptr, selection_placement.catch_mode);
    if (auto* candidate = std::get_if<EvaluationPlan>(&rebuilt))
      return FinishResultSavedEvaluation(graph, std::move(*candidate), for_of, exception_regions);
    return rebuilt;
  }
  LiteralProjectionRetry original_retry;
  {
    auto original = BuildEvaluation(graph, declarations, object_definitions, incoming, functions, modules,
        EvaluationFlow::kPhased, demands, initializers, closure_writes, definitions, receiver_guards, entry_demands,
        self_order, {}, arrays, guarded, for_of, derived, PhasePrefixDomain::kPredicate,
        selection_placement, ExceptionStageDomain::kOriginal, nullptr, {}, {}, cell_coverage, receiver_uses,
        exception_regions, &iterator_proof, sendable_environments, class_storage, CatchPhiBindings::kPreserve,
        &original_retry, class_input, {}, lexical_receiver_checks, &prepared_cells, nullptr, &settled_syntax, &checked_input);
    auto* plan = std::get_if<EvaluationPlan>(&original);
    if (!plan) {
      const auto& error = std::get<EvaluationFailure>(original);
      // Even when every direct array input is selected, an earlier read or
      // nested join may still fall outside its predicate interval. Rebuild
      // with selection prefixes and require the same complete span proof.
      // Array construction can reject the same interval before operand
      // placement. The selection domain must prove the full event order
      // and exception snapshots in either case.
      const auto* array_error = std::get_if<ArrayInitializationError>(&error.evaluation.plan_cause);
      const bool array_span = (error == Error::kOrder &&
          error.evaluation.obligation == EvaluationObligation::kProjection &&
          error.evaluation.input_check == EvaluationInputCheck::kArrayOperandUse) ||
          (error == Error::kUnsupportedOperation && array_error &&
           *array_error == ArrayInitializationError::kOrder);
      if (error == Error::kOwnership && error.evaluation.obligation == EvaluationObligation::kProjection) {
        const auto allocation = error.evaluation.location.operation;
        if (allocation && allocation->value < graph.ops.size() &&
            std::holds_alternative<analysis::ValueObjectAllocation>(graph.ops[allocation->value].operation)) {
          // A composed call can invalidate a saved field prefix. Keep
          // independent saves at their original sites and rebuild all
          // field, receiver and exception ownership without the forest.
          LiteralProjectionRetry separate;
          separate.separate_field_prefixes = true;
          auto retry = build_selected(ExceptionStageDomain::kOriginal, {}, nullptr,
              CatchPhiBindings::kPreserve, &separate);
          if (auto* candidate = std::get_if<EvaluationPlan>(&retry))
            return FinishResultSavedEvaluation(graph, std::move(*candidate), for_of, exception_regions);
          const auto& refused = std::get<EvaluationFailure>(retry);
          if (refused == Error::kResourceLimit || refused == Error::kWorkLimit) return retry;
        }
      }
      if (error == Error::kOwnership && error.evaluation.obligation == EvaluationObligation::kLogicalInput) {
        const auto branch = error.evaluation.location.operation;
        if (branch && branch->value < graph.ops.size() &&
            std::holds_alternative<analysis::ValueBranch>(graph.ops[branch->value].operation)) {
          // A replayed selection can lose its former execution owner after
          // composition. Start over from the graph, retaining only the
          // failing control transfer. Never repair a certificate in place.
          auto retry = build_selected(ExceptionStageDomain::kOriginal, {}, nullptr,
              CatchPhiBindings::kPreserve, nullptr, {}, {}, nullptr, {}, branch);
          if (auto* candidate = std::get_if<EvaluationPlan>(&retry))
            return FinishResultSavedEvaluation(graph, std::move(*candidate), for_of, exception_regions);
          const auto& refused = std::get<EvaluationFailure>(retry);
          if (refused == Error::kResourceLimit || refused == Error::kWorkLimit) return retry;
        }
      }
      if (error == Error::kCatchState && error.evaluation.obligation == EvaluationObligation::kProjection) {
        // A literal folded into a call may need one Before snapshot for
        // several throws. Try the same checked catch bindings used by
        // Reference recovery even when the initial schedule could not be
        // published. Rebuild from the immutable input, never from a
        // partially constructed emission group.
        for (const auto bindings : {CatchPhiBindings::kPreserve, CatchPhiBindings::kReuse,
                                    CatchPhiBindings::kEquivalent}) {
          auto retry = build_selected(ExceptionStageDomain::kUniform, {}, nullptr, bindings);
          if (auto* candidate = std::get_if<EvaluationPlan>(&retry)) {
            retry = FinishResultSavedEvaluation(graph, std::move(*candidate), for_of, exception_regions);
            if (auto* proved = std::get_if<EvaluationPlan>(&retry); proved && member_references_inline(*proved))
              return retry;
          }
          if (const auto* refused = std::get_if<EvaluationFailure>(&retry);
              refused && (*refused == Error::kResourceLimit || *refused == Error::kWorkLimit)) return retry;
        }
        return original;
      }
      const bool projection_conflict = error == Error::kOwnership &&
          error.evaluation.obligation == EvaluationObligation::kProjection &&
          !error.evaluation.location.operation;
      if (!array_span && !projection_conflict && !original_retry.expand_selection_domain &&
          (error != Error::kUnsupportedOperation ||
          error.evaluation.input_check != EvaluationInputCheck::kLiteralStagedStorage ||
          error.evaluation.obligation != EvaluationObligation::kProjection)) return original;
    } else {
      if (member_references_inline(*plan)) {
        return original;
      }
    }
  }
  if (settled_syntax) {
    // The narrower prefix plan already established a valid spelling without
    // these optional fusions. Start from those choices. If the expanded
    // schedule needs any of the omitted syntax, keep the full search below.
    auto selected = build_selected(ExceptionStageDomain::kOriginal, {}, nullptr,
        CatchPhiBindings::kPreserve, nullptr, {}, {}, &*settled_syntax);
    if (auto* plan = std::get_if<EvaluationPlan>(&selected);
        plan && member_references_inline(*plan)) {
      return selected;
    }
  }
  const auto represented = [&](const EvaluationPlan& checked, analysis::OpId call, analysis::OpId property) {
    return PhasedMemberReferencePlaced(graph, checked, call, property);
  };
  struct Reference { analysis::OpId call, property; };
  const auto first_missing = [&](const EvaluationPlan& checked, std::size_t begin = 0)
      -> std::optional<Reference> {
    for (std::size_t i = begin; i < graph.ops.size(); ++i) {
      const analysis::OpId call{static_cast<std::uint32_t>(i)};
      if (!NeedsMemberReference(graph, checked, call)) continue;
      if (const auto property = MemberProperty(graph, checked, call);
          property && !represented(checked, call, *property)) return Reference{call, *property};
    }
    return std::nullopt;
  };
  // Only a still-unplaced member can try new argument read placements.
  // Spelling a repeated immediate or sharing a private phi snapshot changes
  // the visible-use census. Replay placement on the same ValueProgram with
  // the checked availability, cells and iteration proofs already in scope.
  // A returned plan owns its search result. Reuse even a negative result
  // on the unchanged fallback, but never carry it across a replacement.
  const auto retry_arguments = [&](std::variant<EvaluationPlan, EvaluationFailure> selected,
                                   std::optional<Reference>& pending,
                                   std::vector<analysis::OpId>& repeats)
      -> std::variant<EvaluationPlan, EvaluationFailure> {
    auto* prior = std::get_if<EvaluationPlan>(&selected);
    if (!prior || receiver_uses != ReceiverUses::kMemberReference ||
        prior->phase_selection_placement == PhaseSelectionPlacement::kStatements) return selected;
    const auto missing = first_missing(*prior);
    pending = missing;
    if (!missing) return selected;
    const auto* invoke = std::get_if<analysis::ValueInvoke>(&graph.ops[missing->call.value].operation);
    if (!invoke || !invoke->arguments) return selected;
    try {
      repeats = ProposeRepeatedArgumentImmediates(graph, *prior, missing->call);
    } catch (TreeStructureError error) {
      if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
      return selected;
    }
    // Changed argument placements can expose a selection inside a saved
    // result. Finish that schedule on the rebuilt plan before judging the
    // enclosing Reference. Keep already placed calls byte-stable.
    const auto finish_argument = [&](std::variant<EvaluationPlan, EvaluationFailure>& replacement) -> EvaluationPlan* {
      auto* candidate = std::get_if<EvaluationPlan>(&replacement);
      if (!candidate || MemberProperty(graph, *candidate, missing->call) != missing->property) return nullptr;
      if (represented(*candidate, missing->call, missing->property)) return candidate;
      replacement = FinishResultSavedEvaluation(graph, std::move(*candidate), for_of, exception_regions);
      candidate = std::get_if<EvaluationPlan>(&replacement);
      if (!candidate || MemberProperty(graph, *candidate, missing->call) != missing->property ||
          !represented(*candidate, missing->call, missing->property)) return nullptr;
      return candidate;
    };
    if (!repeats.empty()) {
      auto replacement = build_selected(prior->exception_stage_domain, {}, nullptr,
          CatchPhiBindings::kPreserve, nullptr, repeats);
      if (auto* proved = finish_argument(replacement)) {
        pending = first_missing(*proved);
        return replacement;
      }
    }
    const auto* order = analysis::PhasedAvailabilityScope::Dominators(graph);
    if (!order) return selected;
    auto proposal = ProposeSelectionSnapshotAliases(graph, *prior, *order);
    const auto* snapshots = std::get_if<SelectionSnapshotAliases>(&proposal);
    if (!snapshots || snapshots->values.empty()) return selected;
    auto replacement = build_selected(prior->exception_stage_domain, snapshots->values,
        nullptr, CatchPhiBindings::kPreserve, nullptr, repeats);
    if (auto* proved = finish_argument(replacement)) {
      if (!first_missing(*proved)) {
        pending.reset();
        return replacement;
      }
      return selected;
    }
    return selected;
  };
  LiteralProjectionRetry literal_retry;
  auto expanded = build_selected(ExceptionStageDomain::kOriginal, {},
      nullptr, CatchPhiBindings::kPreserve, &literal_retry);
  auto* prior = std::get_if<EvaluationPlan>(&expanded);
  if (!prior) {
    // A phi materialized immediately at a join can split an optional
    // selection from the following nullish test inside a spread. Retry
    // from the original graph, retaining every physical spread event.
    const auto& refused = std::get<EvaluationFailure>(expanded);
    if (refused.evaluation.input_check == EvaluationInputCheck::kArrayOperandUse && !for_of) {
      auto copies = ArrayJoinCopies(graph);
      if (!copies.empty()) {
        auto retry = build_selected(ExceptionStageDomain::kOriginal, copies);
        if (auto* plan = std::get_if<EvaluationPlan>(&retry))
          return FinishResultSavedEvaluation(graph, std::move(*plan), for_of, exception_regions);
        const auto& error = std::get<EvaluationFailure>(retry);
        if (error == Error::kWorkLimit || error == Error::kResourceLimit) return retry;
      }
    }
    if (refused.evaluation.input_check == EvaluationInputCheck::kArrayOperandUse && original_retry.uniform_catch)
      literal_retry.uniform_catch = true;
    if (!literal_retry.pending_native_object && !literal_retry.uniform_catch && !literal_retry.retain_indexed_selections &&
        !literal_retry.native_after_retention && !original_retry.array_catch_bindings &&
        !literal_retry.failed_indexed && literal_retry.field_calls.empty()) return expanded;
    // Retain the established uniform-catch route. A failed private array
    // can also keep its early branch values at their original phi bindings,
    // so only the private writes move to the verified final commit.
    const auto replan = [&](ExceptionStageDomain stages,
                            std::optional<analysis::OpId> retain_indexed_selections,
                            LiteralProjectionRetry* proposal = nullptr)
        -> std::optional<std::variant<EvaluationPlan, EvaluationFailure>> {
      auto retry = build_selected(stages, {}, nullptr,
          CatchPhiBindings::kPreserve, proposal, {}, retain_indexed_selections);
      if (auto* plan = std::get_if<EvaluationPlan>(&retry)) {
        return FinishResultSavedEvaluation(graph, std::move(*plan), for_of, exception_regions);
      }
      const auto& failure = std::get<EvaluationFailure>(retry);
      if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return retry;
      return {};
    };
    if (literal_retry.uniform_catch)
      if (auto result = replan(ExceptionStageDomain::kUniform, {})) return std::move(*result);
    if (literal_retry.retain_indexed_selections)
      if (auto result = replan(ExceptionStageDomain::kOriginal, literal_retry.retain_indexed_selections))
        return std::move(*result);
    if (literal_retry.native_after_retention) {
      // Preserve an already supported catch/array layout. Use the changed
      // retained-array premise only after the established alternatives fail.
      LiteralProjectionRetry native_retry;
      native_retry.retained_native = RetainedNativeFields::kRetry;
      if (auto result = replan(ExceptionStageDomain::kOriginal, {}, &native_retry)) return std::move(*result);
    }
    if (original_retry.array_catch_bindings) {
      auto retry = build_selected(ExceptionStageDomain::kUniform, {}, nullptr, CatchPhiBindings::kReuse);
      if (auto* plan = std::get_if<EvaluationPlan>(&retry))
        return FinishResultSavedEvaluation(graph, std::move(*plan), for_of, exception_regions);
      const auto& failure = std::get<EvaluationFailure>(retry);
      if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return retry;
    }
    if (literal_retry.failed_indexed) {
      // A nested selection or call can prevent relocating earlier operands
      // to the last write. Replay the original construction from allocation
      // using the same ordered element proof as a spread array.
      LiteralProjectionRetry indexed;
      indexed.indexed_array_trial = literal_retry.failed_indexed;
      if (auto result = replan(ExceptionStageDomain::kOriginal, {}, &indexed))
        return std::move(*result);
      if (literal_retry.uniform_catch)
        if (auto result = replan(ExceptionStageDomain::kUniform, {}, &indexed))
          return std::move(*result);
    }
    if (!literal_retry.field_calls.empty()) {
      // Request all affected References together. No operation placement
      // or partially proved literal survives from the rejected candidate.
      for (const auto stage : {ExceptionStageDomain::kOriginal, ExceptionStageDomain::kUniform}) {
        if (stage == ExceptionStageDomain::kUniform && !literal_retry.uniform_catch) break;
        auto retry = build_selected(stage, {}, nullptr, CatchPhiBindings::kPreserve,
            nullptr, {}, {}, nullptr, literal_retry.field_calls);
        if (auto* plan = std::get_if<EvaluationPlan>(&retry))
          retry = FinishResultSavedEvaluation(graph, std::move(*plan), for_of, exception_regions);
        if (const auto* proved = std::get_if<EvaluationPlan>(&retry)) {
          if (!first_missing(*proved)) return retry;
        } else {
          const auto& failure = std::get<EvaluationFailure>(retry);
          if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return retry;
        }
      }
    }
    if (literal_retry.pending_native_object) {
      // A spread must execute before a subsequent selection, even if the
      // target has not escaped. Reconsider the field forest as a whole
      // with independently checked catch snapshots. Never defer the copy
      // to the last definition or convert a definition to an ordinary Set.
      for (const auto bindings : {CatchPhiBindings::kPreserve, CatchPhiBindings::kReuse,
                                  CatchPhiBindings::kEquivalent}) {
        if (bindings != CatchPhiBindings::kPreserve && !literal_retry.uniform_catch) break;
        LiteralProjectionRetry separate;
        separate.separate_field_prefixes = true;
        auto retry = build_selected(literal_retry.uniform_catch ? ExceptionStageDomain::kUniform :
            ExceptionStageDomain::kOriginal, {}, nullptr, bindings, &separate, {}, {}, nullptr,
            literal_retry.field_calls);
        if (auto* plan = std::get_if<EvaluationPlan>(&retry)) {
          retry = FinishResultSavedEvaluation(graph, std::move(*plan), for_of, exception_regions);
          if (auto* proved = std::get_if<EvaluationPlan>(&retry); proved && member_references_inline(*proved))
            return retry;
        }
        if (const auto* error = std::get_if<EvaluationFailure>(&retry);
            error && (error->kind == Error::kWorkLimit || error->kind == Error::kResourceLimit)) return retry;
      }
    }
    return expanded;
  }
  if (member_references_inline(*prior)) return expanded;
  // Staging catch snapshots does not settle argument order. Both routes
  // must carry unresolved lookups into the same checked placement trial.
  const auto place_arguments = [&](std::variant<EvaluationPlan, EvaluationFailure> input)
      -> std::variant<EvaluationPlan, EvaluationFailure> {
    std::optional<Reference> pending;
    std::vector<analysis::OpId> repeated;
    auto selected = retry_arguments(std::move(input), pending, repeated);
    const auto* current = std::get_if<EvaluationPlan>(&selected);
    if (!current || !current->phis || receiver_uses != ReceiverUses::kMemberReference ||
        current->phase_selection_placement == PhaseSelectionPlacement::kStatements) return selected;
    if (!pending) return selected;
    // A single new schedule must account for every missing Reference.
    // Collect demands in operation order without rebuilding per call.
    std::vector<analysis::OpId> requests;
    try {
      for (auto next = pending; next; next = first_missing(*current, next->call.value + 1)) {
        const auto* invoke = std::get_if<analysis::ValueInvoke>(&graph.ops[next->call.value].operation);
        if (invoke && invoke->arguments) requests.push_back(next->call);
      }
    } catch (const std::bad_alloc&) { return Error::kResourceLimit;
    } catch (const std::length_error&) { return Error::kResourceLimit; }
    if (requests.empty()) return selected;
    // The same immutable observations can expose nested selections even
    // when only the eager argument trial can place their enclosing lookup.
    auto direct = build_selected(current->exception_stage_domain, {}, nullptr,
        CatchPhiBindings::kPreserve, nullptr, repeated, {}, nullptr, requests);
    if (const auto* checked = std::get_if<EvaluationPlan>(&direct);
        checked && !first_missing(*checked) &&
        std::ranges::all_of(requests, [&](analysis::OpId call) {
          return MemberProperty(graph, *checked, call) == MemberProperty(graph, *current, call);
        })) return direct;
    return selected;
  };
  if (!prior->exceptions || std::ranges::none_of(prior->exceptions->staging,
      [](const auto& slot) { return slot.has_value(); })) {
    return place_arguments(FinishResultSavedEvaluation(graph, std::move(*prior), for_of, exception_regions));
  }
  auto staged = build_selected(ExceptionStageDomain::kUniform, {});
  if (std::holds_alternative<EvaluationPlan>(staged)) {
    *prior = EvaluationPlan{};  // Release the previous arena.
  } else {
    const auto& failure = std::get<EvaluationFailure>(staged);
    if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return staged;
    staged = std::move(expanded);
  }
  auto current = FinishResultSavedEvaluation(graph, std::move(std::get<EvaluationPlan>(staged)), for_of, exception_regions);
  auto* existing = std::get_if<EvaluationPlan>(&current);
  if (!existing) return current;
  const auto extend_copy_arms = [&](EvaluationPlan& plan, Reference missing,
                                    RetainedArmStage stage = RetainedArmStage::kAny) {
    // Extend only an unresolved Reference. Keep the current phi schedules
    // and checked placements; a second full evaluation attempt is unnecessary.
    auto result = RetainedArmTrial::kRefused;
    try {
      result = TryRetainedCopyArms(graph, plan, missing.call, for_of, exception_regions, stage);
    } catch (const EvaluationFailure&) {
      return RetainedArmTrial::kRefused;
    } catch (Error) {
      return RetainedArmTrial::kRefused;
    } catch (TreeStructureError) {
      return RetainedArmTrial::kRefused;
    }
    return result;
  };
  const auto missing = first_missing(*existing);
  if (!missing) return current;
  // Equal catch values can have different SSA names at the original Before
  // ports. Prove the dominating saved value on the retained plan, including
  // when the attempt to combine the raw snapshots could not produce a plan.
  auto proposal = BuildCatchSnapshotAliases(graph, *existing);
  if (const auto* error = std::get_if<EvaluationFailure>(&proposal)) return *error;
  auto& aliases = std::get<CatchSnapshotAliases>(proposal);
  const auto retry_equal_phis = [&](std::variant<EvaluationPlan, EvaluationFailure> selected)
      -> std::variant<EvaluationPlan, EvaluationFailure> {
    auto* prior = std::get_if<EvaluationPlan>(&selected);
    if (!prior || !aliases.has_equivalent_phi_candidate ||
        prior->phase_selection_placement == PhaseSelectionPlacement::kStatements ||
        represented(*prior, missing->call, missing->property)) return selected;
    // Keep the established source plan unless regrouping the same incoming
    // values can represent this Reference, including every original save.
    // Phi roots can change selection ownership, so recheck placement on the
    // existing immutable ValueProgram and dominance proof.
    auto replacement = build_selected(ExceptionStageDomain::kUniform, {}, nullptr,
        CatchPhiBindings::kEquivalent);
    if (auto* proved = std::get_if<EvaluationPlan>(&replacement);
        proved && MemberProperty(graph, *proved, missing->call) == missing->property &&
        represented(*proved, missing->call, missing->property)) {
      return replacement;
    }
    return selected;
  };
  const auto finish_with_catch_bindings = [&](Reference earlier, Reference pending,
                                             CatchPhiBindings bindings) -> std::optional<EvaluationPlan> {
    auto replacement = build_selected(ExceptionStageDomain::kUniform, aliases.values, nullptr,
        bindings);
    const auto places = [&](const EvaluationPlan& plan, Reference reference) {
      return MemberProperty(graph, plan, reference.call) == reference.property &&
          represented(plan, reference.call, reference.property);
    };
    if (auto* proved = std::get_if<EvaluationPlan>(&replacement);
        proved && places(*proved, earlier) && places(*proved, pending)) {
      if (!first_missing(*proved)) return std::move(*proved);
    }
    return {};
  };
  std::optional<CatchPhiBindings> deferred_arms;
  std::optional<CatchPhiBindings> composed_arms;
  std::optional<Reference> next_missing;
  for (const auto catch_bindings : {CatchPhiBindings::kPreserve, CatchPhiBindings::kReuse}) {
    // The retained catch binding is proved independently of aliases between
    // staged Before snapshots. Each route needs its own original premise.
    if (catch_bindings == CatchPhiBindings::kPreserve && aliases.values.empty()) continue;
    if (catch_bindings == CatchPhiBindings::kReuse && !aliases.has_catch_phi_candidate) break;
    bool exact = false;
    auto alternative = build_selected(ExceptionStageDomain::kUniform, aliases.values, &exact, catch_bindings);
    auto* alternate = std::get_if<EvaluationPlan>(&alternative);
    const bool same_reference = alternate && MemberProperty(graph, *alternate, missing->call) == missing->property;
    bool resolved = same_reference && represented(*alternate, missing->call, missing->property);
    if (same_reference && !resolved && !aliases.values.empty()) {
      // A single Reference can need both the dominating copies and its
      // retained arm. Finish that proof while this checked plan is live.
      const auto trial = extend_copy_arms(*alternate, *missing, RetainedArmStage::kIndependent);
      if (trial == RetainedArmTrial::kDeferred) {
        if (!deferred_arms) {
          deferred_arms = catch_bindings;
          const auto begin = static_cast<std::size_t>(missing->call.value) + 1;
          if (receiver_uses == ReceiverUses::kMemberReference) {
            const auto next = first_missing(*existing, begin);
            if (next) next_missing = *next;
          }
        }
        // The arm may share its snapshot with the member read, while this
        // checked plan already places a different Reference. Remember both
        // premises before releasing the alternative's arena.
        if (!composed_arms && next_missing &&
            MemberProperty(graph, *alternate, next_missing->call) == next_missing->property &&
            represented(*alternate, next_missing->call, next_missing->property)) composed_arms = catch_bindings;
      }
      resolved = represented(*alternate, missing->call, missing->property);
    }
    if (resolved) {
      const bool can_compare = receiver_uses == ReceiverUses::kMemberReference &&
          alternate->phase_selection_placement != PhaseSelectionPlacement::kStatements;
      const bool can_reuse_catch = can_compare && catch_bindings == CatchPhiBindings::kPreserve &&
          aliases.has_catch_phi_candidate;
      const bool can_reuse_equivalent = can_compare && aliases.has_equivalent_phi_candidate;
      const bool compare_bindings = can_reuse_catch || can_reuse_equivalent;
      const bool repair_arms = !alternate->retained_copy_arms && alternate->phis &&
          alternate->phase_prefix_domain == PhasePrefixDomain::kSelection &&
          alternate->phase_selection_placement != PhaseSelectionPlacement::kStatements;
      if (repair_arms || compare_bindings) {
        // The alias proof may settle one call while exposing another call's
        // retained arms. Keep this plan as the fallback for the next call.
        // The previous arena can be released before any further proof.
        *existing = EvaluationPlan{};
        if (!compare_bindings) decltype(aliases.values){}.swap(aliases.values);
        auto next = first_missing(*alternate);
        if (next && repair_arms) {
          const auto trial = extend_copy_arms(*alternate, *next);
          if (compare_bindings && trial == RetainedArmTrial::kPublished) next = first_missing(*alternate);
        }
        // A later Reference can need a forwarded ordinary phi even when
        // the first Reference already has compatible catch bindings.
        // Keep the established plan unless a checked alternative places both
        // References and leaves no unresolved Reference in the method.
        if (compare_bindings && next) {
          if (can_reuse_catch)
            if (auto complete = finish_with_catch_bindings(*missing, *next, CatchPhiBindings::kReuse))
              return std::move(*complete);
          if (can_reuse_equivalent)
            if (auto complete = finish_with_catch_bindings(*missing, *next, CatchPhiBindings::kEquivalent))
              return std::move(*complete);
        }
      }
      return alternative;
    }
    if (const auto* error = std::get_if<EvaluationFailure>(&alternative);
        error && (*error == Error::kWorkLimit || *error == Error::kResourceLimit)) return *error;
    if (!exact) break;
  }
  extend_copy_arms(*existing, *missing);
  const auto still_missing = [&](const EvaluationPlan& plan, Reference reference) {
    return NeedsMemberReference(graph, plan, reference.call) &&
        MemberProperty(graph, plan, reference.call) == reference.property &&
        !represented(plan, reference.call, reference.property);
  };
  if (!deferred_arms || receiver_uses != ReceiverUses::kMemberReference)
    return retry_equal_phis(place_arguments(std::move(current)));
  // Prefer the established schedule. If it places the first Reference but
  // still cannot place the next one, replay the alternative that proved the
  // next Reference and admitted an arm for the first. Neither fact by itself
  // suffices to replace the ordinary schedule.
  const bool combined = !still_missing(*existing, *missing);
  auto retry_mode = deferred_arms;
  if (combined) {
    current = retry_equal_phis(place_arguments(std::move(current)));
    existing = std::get_if<EvaluationPlan>(&current);
    if (!existing || !composed_arms || !next_missing || !still_missing(*existing, *next_missing)) return current;
    retry_mode = composed_arms;
  }
  auto retry = build_selected(ExceptionStageDomain::kUniform, aliases.values, nullptr, *retry_mode);
  if (auto* alternate = std::get_if<EvaluationPlan>(&retry);
      alternate && MemberProperty(graph, *alternate, missing->call) == missing->property) {
    if (!represented(*alternate, missing->call, missing->property)) {
      extend_copy_arms(*alternate, *missing);
    }
    if (represented(*alternate, missing->call, missing->property)) {
      if (!combined || !first_missing(*alternate)) return retry;
    }
  }
  return combined ? std::move(current) : retry_equal_phis(std::move(current));
}
}  // namespace abcd::source
