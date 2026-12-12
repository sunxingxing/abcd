// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_value_regions.h"
#include "../analysis/phased_availability_scope.h"
#include "object_rest_plan.h"
#include "recovery_scratch.h"
#include "numeric_update.h"
#include "effect_order.h"
#include "evaluation_plan.h"
#include "class_key_operands.h"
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
  bool writes = false;
  bool calls_with_arguments = false;
  bool conversions = false;
  bool numeric_updates = false;
};
struct EvaluationInputChecks {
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
  std::optional<analysis::OpId> retain_indexed_selections;
  bool native_after_retention = false;
  RetainedNativeFields retained_native = RetainedNativeFields::kDefer;
  void ResetEvidence() {
    expand_selection_domain = false;
    uniform_catch = false;
    retain_indexed_selections.reset();
    native_after_retention = false;
  }
};
std::variant<EvaluationPlan, EvaluationFailure> FinishResultSavedEvaluation(
    const analysis::ValueProgram&, EvaluationPlan, analysis::SemanticBudget,
    const ForOfEvaluationInput*, const analysis::ExceptionRegions*);
std::variant<EvaluationPlan, EvaluationFailure> BuildEvaluationAttempt(
    const analysis::ValueProgram& graph, std::span<const DeferredCellInitialization> declarations,
    std::span<const MemberDefinitionSite> object_definitions,
    analysis::SemanticBudget budget, IncomingCells incoming, std::span<const FunctionBinding> functions,
    std::span<const ModuleEvaluation> modules, EvaluationFlow flow,
    std::shared_ptr<const CellEvaluation>& prepared_cells,
    std::optional<EvaluationInputChecks>& checked_input,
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
    std::uint64_t* spent = nullptr, bool* exact_cost = nullptr,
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
  EvaluationDiagnostic witness(graph);
  const auto Require = [&](bool condition, Error error) { if (!condition) throw EvaluationFailure{error, witness.Get()}; };
  auto work = budget.work; auto bytes = budget.bytes;
  bool measured = false;
  if (literal_retry) literal_retry->ResetEvidence();
  struct WorkReport {
    std::uint64_t* output; std::uint64_t initial; const std::uint64_t& remaining;
    const bool& measured; bool* exact;
    ~WorkReport() {
      if (output) *output = measured ? initial - remaining : initial;
      if (exact) *exact = measured;
    }
  } report{spent, budget.work, work, measured, exact_cost};
  constexpr unsigned kPollVisits = 32;
  unsigned visits_until_poll = 1;
  const auto step = [&](std::size_t count = 1) {
    if (!--visits_until_poll) {
      visits_until_poll = kPollVisits;
      MethodTiming::Poll<kPollVisits>();
    }
    Require(count <= work, Error::kWorkLimit);
    work -= count;
  };
  const auto admit = [&](std::size_t count, std::size_t width) {
    Require(count <= bytes / width, Error::kResourceLimit);
    bytes -= count * width;
  };
  EvaluationPlan plan{graph.revision, graph.cfg_revision, {}};
  const auto* retained_for_in = ScopedForInPlan::Checked(graph);
  const auto needs_native_storage = [&](const ObjectInit& object) {
    return object.requires_native &&
        (plan.logical_objects.empty() || !plan.logical_objects[object.allocation.value]) &&
        !ArrayOwnsStagedObject(*plan.literals, object);
  };
  const auto iterator_setup = [&]() -> std::optional<EvaluationFailure> {
    analysis::SemanticBudget left{bytes, work};
    const auto error = BuildForOfEvaluation(graph, *for_of, plan, left, iterator_proof);
    bytes = left.bytes;
    work = left.work;
    return error;
  };

  // Only the candidate plan survives assembly. The independent verifier
  // borrows the allowance after all builder indexes and proof scratch die.
  const auto assemble = [&]() -> std::optional<EvaluationFailure> {
    Require(incoming == IncomingCells::kReject || incoming == IncomingCells::kConditional, Error::kUnsupportedOperation);
    if (for_of && iterator_proof && *iterator_proof)
      if (const auto error = iterator_setup()) return *error;
    EvaluationFlowOrder phased_dominators;
    const bool retain_arrays = flow == EvaluationFlow::kPhased && phased_prefixes == PhasePrefixDomain::kSelection;
    const auto availability = CheckEvaluationFlow(graph, flow, {bytes, work},
        retain_arrays || for_of ? &phased_dominators : nullptr);
    if (const auto* error = std::get_if<EvaluationFailure>(&availability)) return *error;
    step(std::get<std::uint64_t>(availability));
    admit(phased_dominators.Bytes(), 1);
    Require(graph.ops.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    const bool has_phi = EvaluationHasLivePhi(graph, step);
    plan.cell_coverage = cell_coverage;
    plan.flow = flow;
    plan.phase_prefix_domain = phased_prefixes;
    plan.phase_selection_placement = selection_placement.placement;
    plan.retain_indexed_selections = selection_placement.retain_indexed_selections;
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
        Require(GrowSyntax(placements, 1, bytes), Error::kResourceLimit);
        placements.push_back({block, join});
      };
      if (skeleton.forward_regions) {
        const auto local = LocalForwardValueRegions(*skeleton.forward_regions);
        plan.phase_selection_placement = local.empty() ?
            PhaseSelectionPlacement::kStatements : PhaseSelectionPlacement::kValueRegions;
        for (const auto& region : local) for (const auto original : std::span(region.blocks).first(region.blocks.size() - 1)) {
          step();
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
          step();
          const auto& node = skeleton.nodes[i];
          if (!node.arms || node.next) continue;
          if (const auto block = phase_block({i})) record(*block, {});
        }
      }
      std::sort(placements.begin(), placements.end(), [&](const auto& a, const auto& b) {
        step(); return a.header < b.header;
      });
      placements.erase(std::unique(placements.begin(), placements.end(), [&](const auto& a, const auto& b) {
        step(); return a == b;
      }), placements.end());
    }
    plan.receiver_uses = receiver_uses;
    plan.exception_stage_domain = staging;
    plan.call_spread_contract = array_source.contract;
    if (checked_input) {
      step(graph.ops.size());
    } else {
      EvaluationInputChecks checked;
      for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
        step();
        const analysis::OpId id{i};
        const auto& op = graph.ops[i];
        if (const auto failure = NameSettingRefusal(graph, id, false, array_source.contract)) return *failure;
        if (const auto failure = DynamicImportRefusal(graph, id, array_source.contract)) return *failure;
        if (const auto failure = WideRangeRefusal(graph, id, array_source.contract)) return *failure;
        if (const auto failure = CallSpreadRefusal(graph, id, array_source.contract)) return *failure;
        checked.template_object |= IsTemplateObject(op);
        checked.notification |= std::holds_alternative<analysis::ValueConcurrentNotification>(op.operation);
        checked.enumeration |= op.life == analysis::ValueLife::kLive &&
            std::holds_alternative<analysis::ValueEnumeration>(op.operation);
        checked.holes |= std::holds_alternative<analysis::ValueHole>(op.operation);
      }
      checked_input.emplace(checked);
    }
    const auto& input = *checked_input;
    const bool has_template = input.template_object;
    const bool has_holes = input.holes;
    if(input.notification) {
      auto proof=BuildConcurrentCompletion(graph,{bytes,work});
      if(const auto* failure=std::get_if<ConcurrentFailure>(&proof)) {
        EvaluationFailure e{failure->kind==ConcurrentError::kResourceLimit?Error::kResourceLimit:
            failure->kind==ConcurrentError::kWorkLimit?Error::kWorkLimit:Error::kOwnership};
        e.evaluation.concurrent=*failure;if(failure->operation)e.evaluation.location=OperationLocation(graph,*failure->operation);return e;
      }
      plan.concurrent=std::get<ConcurrentCompletion>(std::move(proof));admit(plan.concurrent->allocated_bytes,1);step(plan.concurrent->work);
    }

    // Increment I connects the two phased production callers. Normal-flow
    // enumeration keeps its existing refusal until its event-order adapter is
    // implemented; raw protocol proofs alone never authorize expression fusion.
    if (input.enumeration && flow == EvaluationFlow::kPhased) {
      if (retained_for_in) bytes += retained_for_in->allocated_bytes;
      analysis::SemanticBudget left{bytes, work};
      if (const auto error = BuildForInEvaluation(graph, plan, left)) return *error;
      bytes = left.bytes; work = left.work;
    }
    if (for_of && !plan.for_of)
      if (const auto error = iterator_setup()) return *error;
    if (!guarded.empty()) {
      Require(flow == EvaluationFlow::kPhased, Error::kOwnership);
      admit(guarded.size(), sizeof(analysis::GuardedRead));
      admit(graph.ops.size(), sizeof(std::optional<GuardedReadPeer>));
      plan.guarded_reads.assign(guarded.begin(), guarded.end());
      plan.guarded_peers.resize(graph.ops.size());
      admit(plan.guarded_reads.capacity() - guarded.size(), sizeof(analysis::GuardedRead));
      admit(plan.guarded_peers.capacity() - graph.ops.size(), sizeof(std::optional<GuardedReadPeer>));
      for (const auto& pair : guarded) {
        step(); Require(pair.read != pair.guard && pair.read.value < graph.ops.size() && pair.guard.value < graph.ops.size() &&
            !plan.guarded_peers[pair.read.value] && !plan.guarded_peers[pair.guard.value], Error::kOwnership);
        plan.guarded_peers[pair.read.value] = GuardedReadPeer{pair.guard, GuardedReadRole::kRead, pair.use};
        plan.guarded_peers[pair.guard.value] = GuardedReadPeer{pair.read, GuardedReadRole::kGuard, pair.use};
      }
    }
    if (derived) {
      plan.derived_protocol.emplace();
      const auto copy = [&](auto& to, const auto& from) {
        using T = typename std::decay_t<decltype(to)>::value_type;
        admit(from.size(), sizeof(T));
        to.assign(from.begin(), from.end());
        admit(to.capacity() - to.size(), sizeof(T));
      };
      copy(plan.derived_protocol->calls, derived->calls);
      copy(plan.derived_protocol->returns, derived->returns);
      copy(plan.derived_protocol->reads, derived->reads);
      copy(plan.derived_protocol->bindings, derived->bindings);
      copy(plan.derived_protocol->implicit_returns, derived->implicit_returns);
    }
    plan.closure_writes = closure_writes;
    plan.arguments = graph.arguments;
    admit(receiver_guards.size(), sizeof(analysis::OpId));
    plan.receiver_guards.assign(receiver_guards.begin(), receiver_guards.end());
    admit(plan.receiver_guards.capacity() - plan.receiver_guards.size(), sizeof(analysis::OpId));
    for (std::size_t i = 0; i < plan.receiver_guards.size(); ++i) {
      step(); const auto id = plan.receiver_guards[i];
      Require((i == 0 || plan.receiver_guards[i - 1] < id) && id.value < graph.ops.size(), Error::kOwnership);
      const auto& op = graph.ops[id.value];
      Require(op.life == analysis::ValueLife::kLive && !op.result && op.use_count == 1 &&
          std::holds_alternative<analysis::ValueSuperCheck>(op.operation), Error::kOwnership);
      Require(op.first_use.value < graph.uses.size(), Error::kInvalidGraph);
      const auto& use = graph.uses[op.first_use.value];
      Require(use.life == analysis::ValueLife::kLive && use.owner == decltype(use.owner){id} &&
          use.role == analysis::OperandRole::kGuardValue && use.purpose == analysis::ReadPurpose::kProtocol,
          Error::kOwnership);
    }

    if (self_order) {
      Require(!self_order->Stores(graph).empty(),Error::kOwnership);
      admit(self_order->AllocatedBytes(),1); plan.self_order = *self_order;
    }
    plan.private_installations = class_input.private_installations;
    auto projected = ProjectClassMembers(graph, initializers, {bytes, work}, definitions,
        plan.self_order ? &*plan.self_order : nullptr, prototype_reads, sendable_environments.get(),
        class_storage, class_input.initializers, PrivateInstallations(plan));
    if (const auto* error = std::get_if<ClassInitializerError>(&projected))
      return *error == ClassInitializerError::kResourceLimit ? Error::kResourceLimit :
          *error == ClassInitializerError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    plan.class_projection = std::get<ClassProjection>(std::move(projected));
    plan.sendable_function_storage = array_source.constants.sendable_function_storage;
    if (plan.sendable_function_storage)
      Require(flow == EvaluationFlow::kPhased && plan.sendable_function_storage->Matches(graph) &&
          !plan.class_projection.sendable_allocation, Error::kOwnership);
    if (!plan.class_projection.sendable_stores.empty()) plan.sendable_environments = sendable_environments;
    admit(plan.class_projection.allocated_bytes, 1); step(plan.class_projection.work);
    const auto* member_guards = analysis::PhasedAvailabilityScope::GuardedEvidence(graph);
    auto members = ProjectEvaluationMembers(graph, plan.class_projection.owners, object_definitions,
        {bytes, work}, member_guards ? member_guards->reads : plan.guarded_reads);
    if (const auto* error = std::get_if<MemberDefinitionError>(&members))
      return *error == MemberDefinitionError::kResourceLimit ? Error::kResourceLimit :
          *error == MemberDefinitionError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    auto merged = std::get<MemberDefinitionProjection>(std::move(members));
    admit(merged.allocated_bytes, 1); step(merged.work);
    plan.member_owners = std::move(merged.owners);
    plan.guarded_member_operands = merged.guarded_operands;
    admit(object_definitions.size(), sizeof(MemberDefinitionSite));
    plan.object_definitions.assign(object_definitions.begin(), object_definitions.end());
    admit(plan.object_definitions.capacity() - object_definitions.size(), sizeof(MemberDefinitionSite));
    admit(initializers.size(), sizeof(ClassInitializerCall));
    plan.class_initializers.assign(initializers.begin(), initializers.end());
    admit(definitions.size(), sizeof(ClassDefinitionSite));
    plan.class_definitions.assign(definitions.begin(), definitions.end());
    admit(plan.class_definitions.capacity() - definitions.size(), sizeof(ClassDefinitionSite));
    admit(plan.class_initializers.capacity() - initializers.size(), sizeof(ClassInitializerCall));
    admit(prototype_reads.size(), sizeof(ClassPrototypeRead));
    plan.class_prototype_reads.assign(prototype_reads.begin(), prototype_reads.end());
    admit(plan.class_prototype_reads.capacity() - prototype_reads.size(), sizeof(ClassPrototypeRead));
    const auto projected_op = [&](std::size_t i) {
      const auto owners = EvaluationMemberOwners(plan);
      return !owners.empty() && owners[i].has_value();
    };
    TreeCheckBudget key_budget({bytes, work});
    const ClassKeyOperands class_keys(graph, plan, key_budget);
    admit(key_budget.Bytes(), 1); step(key_budget.Work());
    // A buffered allocation owns one function binding per method property.
    // Charge actual rows and verify their creation/property ownership.
    admit(functions.size(), sizeof(FunctionBinding));
    plan.functions.reserve(functions.size());
    admit(plan.functions.capacity() - functions.size(), sizeof(FunctionBinding));
    for (const auto& function : functions) {
      step();
      admit(function.captures.size(), sizeof(CellId));
      FunctionBinding owned{function.creation, function.child};
      owned.property = function.property;
      owned.captures.reserve(function.captures.size());
      admit(owned.captures.capacity() - function.captures.size(), sizeof(CellId));
      for (const auto cell : function.captures) { step(); owned.captures.push_back(cell); }
      plan.functions.push_back(std::move(owned));
    }
    Require(modules.size() <= graph.ops.size(), Error::kOwnership);
    admit(modules.size(), sizeof(ModuleEvaluation));
    plan.modules.reserve(modules.size());
    admit(plan.modules.capacity() - modules.size(), sizeof(ModuleEvaluation));
    for (const auto& module : modules) { step(); plan.modules.push_back(module); }
    auto indexed_modules = IndexModuleEvaluations(graph, plan.modules, {bytes, work});
    if (const auto* error = std::get_if<EvaluationFailure>(&indexed_modules)) return *error;
    auto module_index = std::get<ModuleEvaluationIndex>(std::move(indexed_modules));
    admit(module_index.allocated_bytes, 1); step(module_index.work);
    admit(graph.ops.size(), sizeof(std::uint8_t)); step(graph.ops.size());
    std::vector<std::uint8_t> pinned(graph.ops.size());
    admit(pinned.capacity() - graph.ops.size(), sizeof(std::uint8_t));
    admit(graph.ops.size(), sizeof(std::uint8_t));
    step(graph.ops.size()); step(graph.ops.size());
    std::vector<std::uint8_t> literal_allocations(graph.ops.size());
    std::vector<EvaluationUses> visible;
    admit(literal_allocations.capacity() - graph.ops.size(), sizeof(std::uint8_t));
    bool has_definitions = false, has_spread = false, has_object_rest = false;
    bool has_length_write = false;
    const bool has_constants = array_source.constants.operations.size() == graph.ops.size();
    bool has_cells = !demands.empty() || !entry_demands.empty() || !binding_demands.empty();
    bool has_arguments = false;
    std::size_t next_function = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      const auto shape = op.life == analysis::ValueLife::kLive ? DescribeEvaluation(op.operation) : std::nullopt;
      has_object_rest |= op.life == analysis::ValueLife::kLive && std::holds_alternative<analysis::ValueObjectRest>(op.operation);
      has_arguments |= shape && shape->NeedsArgumentFrame();
      has_spread |= op.life == analysis::ValueLife::kLive && std::holds_alternative<analysis::ValueArraySpread>(op.operation);
      has_length_write |= has_constants && op.life == analysis::ValueLife::kLive &&
          std::holds_alternative<analysis::ValueOwnWrite>(op.operation) &&
          ArrayLengthOperation(op, array_source.constants.operations[i], array_source.names) == ArrayLengthAccess::kWrite;
      const bool projected = projected_op(i);
      const bool computed_method = projected && ComputedFunctionNames(plan.call_spread_contract) &&
          IsProjectedComputedObjectMethod(graph, EvaluationMemberOwners(plan), i);
      if (projected && !computed_method && !class_keys.Definition({static_cast<std::uint32_t>(i)})) if (const auto failure = NameSettingRefusal(graph,
          {static_cast<std::uint32_t>(i)}, true)) return *failure;
      step(); has_definitions |= (!projected || computed_method) && op.life == analysis::ValueLife::kLive &&
          IsLiteralDefinition(op.operation);
      has_cells |= op.life == analysis::ValueLife::kLive && NeedsCellEvaluation(op.operation);
      if (op.life == analysis::ValueLife::kLive &&
          (plan.class_projection.owners.empty() || !plan.class_projection.owners[i]) && std::holds_alternative<analysis::ValueFunctionCreation>(op.operation)) {
        Require(next_function < functions.size() && functions[next_function].property == analysis::kNoLiteralProperty &&
            functions[next_function++].creation.value == i, Error::kOwnership);
      } else if (const auto* object = std::get_if<analysis::ValueObjectAllocation>(&op.operation);
                 op.life == analysis::ValueLife::kLive && !projected && object && object->literal) {
        // Zero or more object-literal methods, in key order.
        while (next_function < functions.size() && functions[next_function].creation.value == i) {
          step(); Require(functions[next_function++].property != analysis::kNoLiteralProperty, Error::kOwnership);
        }
        // Creation is ordered, not intrinsically a statement. Environment
        // fences below prevent its subtree from crossing implicit scope state.
      }
    }
    Require(next_function == functions.size(), Error::kOwnership);
    Require(has_arguments == graph.arguments.has_value(), Error::kOwnership);
    if (has_holes) {
      EvaluationInputSite failure;
      auto analyzed = AnalyzeHoleProtocol(graph, {bytes, work}, &failure, plan.for_of ? &*plan.for_of : nullptr);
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
      admit(protocol->allocated_bytes, 1); step(protocol->work);
      plan.holes = std::get<HoleProtocol>(std::move(analyzed));
    }
    if (has_cells && !prepared_cells) {
      const auto writes = functions.empty() ? closure_writes : analysis::ClosureWrites::kLanguage;
      EvaluationInputSite failure;
      auto built = flow == EvaluationFlow::kPhased
          ? BuildPhasedCellEvaluation(graph, {bytes, work}, incoming, writes, demands, &failure, entry_demands)
          : BuildCellEvaluation(graph, {bytes, work}, incoming, writes, demands, entry_demands, &failure, binding_demands);
      if (const auto* error = std::get_if<CellEvaluationError>(&built)) {
        witness.Edit().plan_cause = *error;
        witness.Edit().input_check = failure.check; witness.Use(failure.use); witness.Edit().value = failure.value;
        if (failure.operation) witness.Edit().location = OperationLocation(graph, *failure.operation);
        if (*error == CellEvaluationError::kResourceLimit) return EvaluationFailure{Error::kResourceLimit, witness.Get()};
        if (*error == CellEvaluationError::kWorkLimit) return EvaluationFailure{Error::kWorkLimit, witness.Get()};
        return EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
      }
      auto cells = std::get<CellEvaluation>(std::move(built));
      admit(cells.allocated_bytes, 1); step(cells.work);
      if (!declarations.empty()) {
        // Declaration ownership is an input to expression placement. A first
        // store observed through a child's TDZ must remain a declaration, not
        // an assignment result. Reuse the common activation proof before any
        // assignment proposal; the family still verifies capture publication.
        std::optional<std::size_t> rejected;
        const auto prior_bytes = cells.allocated_bytes;
        CellEvaluationError failure;
        const auto marked = MarkDeferredCells(graph, cells, declarations, {bytes, work}, &rejected, &failure);
        if (!marked) {
          witness.Edit().plan_cause = failure;
          if (failure == CellEvaluationError::kResourceLimit) throw EvaluationFailure{Error::kResourceLimit, witness.Get()};
          if (failure == CellEvaluationError::kWorkLimit) throw EvaluationFailure{Error::kWorkLimit, witness.Get()};
          if (rejected && *rejected < declarations.size() && declarations[*rejected].store.value < graph.ops.size())
            witness.Edit().location = OperationLocation(graph, declarations[*rejected].store);
          throw EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
        }
        admit(cells.allocated_bytes - prior_bytes, 1); step(*marked);
      }
      TreeCheckBudget ownership({bytes + sizeof(CellEvaluation), work});
      auto owned = std::allocate_shared<CellEvaluation>(
          RecoveryAllocator<CellEvaluation>{ownership}, std::move(cells));
      const auto extra = ownership.Bytes() - sizeof(CellEvaluation);
      admit(extra, 1);
      owned->allocated_bytes += extra;
      prepared_cells = std::move(owned);
    }
    if (has_cells) plan.cells = prepared_cells;
    Require(declarations.empty() || plan.cells, Error::kInvalidGraph);
    if (has_phi) {
      auto copies = flow == EvaluationFlow::kNormal ? BuildPhiCopies(graph, {bytes, work})
          : BuildPhasedPhiCopies(graph, {bytes, work}, plan.holes ? PhiDomain::kHoleTransport : PhiDomain::kLanguage,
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
      admit(phis->allocated_bytes, 1); step(phis->work);
      plan.phis = std::move(*phis);
      if (flow == EvaluationFlow::kPhased) {
        const auto projection = plan.for_of ? ExceptionCopyProjection::kForOfProtocol :
            ExceptionCopyProjection::kOriginal;
        auto staged = BuildExceptionCopies(graph, *plan.phis, {bytes, work}, plan.for_of ? std::span<const ForOfUseDisposition>(plan.for_of->uses) : std::span<const ForOfUseDisposition>{},projection);
        if (const auto* error = std::get_if<ExceptionCopyError>(&staged)) {
          if (*error == ExceptionCopyError::kResourceLimit) return Error::kResourceLimit;
          if (*error == ExceptionCopyError::kWorkLimit) return Error::kWorkLimit;
          return Error::kLivePhi;
        }
        plan.exceptions = std::get<ExceptionCopies>(std::move(staged));
        admit(plan.exceptions->allocated_bytes, 1); step(plan.exceptions->work);
      }
    }
    admit(graph.ops.size(), sizeof(OpEvaluation));
    step(graph.ops.size());
    plan.operations.resize(graph.ops.size());
    if (plan.cells) {
      // Classify proved nonthrowing cell checks before literal/corridor planning.
      // Phased initialization uses completed-store facts, including catch paths.
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        step();
        if (!GuardedPeer(plan, {static_cast<std::uint32_t>(i)}) && IsInitializedCellGuard(graph, *plan.cells, analysis::OpId{static_cast<std::uint32_t>(i)}))
          plan.operations[i].kind = EvaluationKind::kCellGuard;
      }
    }
    Require(plan.operations.capacity() <= graph.ops.size(), Error::kResourceLimit);
    if (flow == EvaluationFlow::kPhased || plan.cells) {
      // IR simplification cannot erase reads whose initialization is proved
      // only by the source cell plan. Preserve exact input correspondence.
      const auto live = ElidePureEvaluations(graph, plan, {bytes, work});
      if (const auto* error = std::get_if<EvaluationFailure>(&live)) return *error;
      const auto cost = std::get<EvaluationLivenessCost>(live);
      admit(cost.bytes, 1); step(cost.work);
    }
    // Copy identity belongs to the source projection in either flow. Exact
    // imports retain transport anchors; simplification is an optimization,
    // never a prerequisite for assigning one computation its original site.
    const auto aliases = BuildEvaluationAliases(graph, plan, {bytes, work}, nullptr, snapshot_aliases,
        phased_dominators.Get());
    if (const auto* error = std::get_if<EvaluationFailure>(&aliases)) return *error;
    const auto alias_cost = std::get<EvaluationAliasCost>(aliases);
    admit(alias_cost.bytes, 1); step(alias_cost.work);
    std::optional<ArrayInitializationPlan> arrays;
    std::vector<std::optional<analysis::OpId>> literal_projection;
    const auto member_owners = EvaluationMemberOwners(plan);
    if (has_template) {
      TreeCheckBudget tpl_budget({bytes, work});
      auto proof = std::allocate_shared<TemplateConstructions>(
          RecoveryAllocator<TemplateConstructions>{tpl_budget},
          BuildTemplateConstructions(graph, plan.aliases, array_source.contract, tpl_budget));
      plan.templates = std::move(proof);
      admit(tpl_budget.Bytes(), 1);
      step(tpl_budget.Work());
    }
    const bool construct_arrays = has_spread || (has_length_write &&
        [&] {
          for (std::size_t i = 0; i < graph.ops.size(); ++i) {
            step(); const auto& op = graph.ops[i];
            if (op.life != analysis::ValueLife::kLive ||
                !std::holds_alternative<analysis::ValueOwnWrite>(op.operation) ||
                ArrayLengthOperation(op, array_source.constants.operations[i], array_source.names) !=
                    ArrayLengthAccess::kWrite) continue;
            const auto base = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value].operand);
            const auto* value = std::get_if<analysis::ValueId>(&base);
            const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
            if (result && std::holds_alternative<analysis::ValueArrayAllocation>(graph.ops[result->op.value].operation))
              return true;
          }
          return false;
        }());
    if (has_template || construct_arrays) {
      admit(graph.ops.size(), sizeof(std::optional<analysis::OpId>));
      literal_projection.resize(graph.ops.size());
      admit(literal_projection.capacity() - graph.ops.size(), sizeof(std::optional<analysis::OpId>));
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
    const auto build_fields = [&](std::span<const std::optional<std::uint32_t>> buffers,
                                  analysis::SemanticBudget allowance) {
      const auto projected = literal_projection.empty() ? member_owners : std::span<const std::optional<analysis::OpId>>(literal_projection);
      EvaluationInputSite failure;
      auto built = flow == EvaluationFlow::kPhased ?
          BuildPhasedLiteralPlan(graph, plan, allowance, module_index.peers, projected, &failure, buffers) :
          BuildLiteralPlan(graph, allowance, module_index.peers, projected, plan.receiver_guards,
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
          std::span<const std::optional<std::uint32_t>> buffers, analysis::SemanticBudget allowance)
          -> const LiteralPlan& {
        Require(literal_projection.size() <= allowance.work, Error::kWorkLimit);
        allowance.work -= literal_projection.size();
        step(literal_projection.size());
        project_literals(owners);
        build_fields(buffers, allowance);
        return *plan.literals;
      };
      const PrepareLiteralFields fields = std::cref(prepare_fields);
      auto built = BuildArrayInitializations(graph, array_source.contract, array_source.constants, array_source.names,
          {bytes, work}, &plan, &failure, fields);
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
      admit(arrays->allocated_bytes, 1);
      step(arrays->work);
      step(literal_projection.size());
      if (project_literals(arrays->owners)) {
        // Discarded inactive array writes change the field proof's inputs.
        // Fresh array verification will check the replay against the final plan.
        plan.literals.reset();
      }
    } else if (has_template) {
      step(literal_projection.size());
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
          auto counted = ArrayBufferCounts(graph, array_source.constants, array_source.names, {bytes, work});
          if (auto* counts = std::get_if<std::vector<std::optional<std::uint32_t>>>(&counted)) buffers = std::move(*counts);
          else if (const auto error = std::get<ArrayInitializationError>(counted);
              error == ArrayInitializationError::kResourceLimit || error == ArrayInitializationError::kWorkLimit)
            return error == ArrayInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kWorkLimit;
        }
        step(graph.ops.size());
        admit(buffers.capacity(), sizeof(std::optional<std::uint32_t>));
        build_fields(arrays ? std::span<const std::optional<std::uint32_t>>(arrays->metadata.buffers) : std::span(buffers), {bytes, work});
        step(plan.literals->work);
      }
      plan.literals->arrays = std::move(arrays);
      admit(plan.literals->allocated_bytes, 1);
      if (plan.literals->arrays) {
        const auto& array_immediates = plan.literals->arrays->repeated_immediates;
        if (!array_immediates.empty()) {
          auto& repeated = plan.literals->repeated_immediates;
          auto& nested = plan.literals->nested;
          if (repeated.empty()) {
            admit(graph.ops.size(), sizeof(std::uint8_t));
            repeated.resize(graph.ops.size());
            admit(repeated.capacity() - graph.ops.size(), sizeof(std::uint8_t));
            plan.literals->allocated_bytes += repeated.capacity();
          }
          if (nested.empty()) {
            admit(graph.ops.size(), sizeof(std::optional<analysis::UseId>));
            nested.resize(graph.ops.size());
            admit(nested.capacity() - graph.ops.size(), sizeof(std::optional<analysis::UseId>));
            plan.literals->allocated_bytes += nested.capacity() * sizeof(std::optional<analysis::UseId>);
          }
          for (std::size_t i = 0; i < array_immediates.size(); ++i) {
            step();
            if (!array_immediates[i]) continue;
            repeated[i] = 1;
            nested[i].reset();
          }
        }
        // A sealed spread expression consumes its private cursor arguments.
        // Recompute source liveness before assigning roots and phi arms.
        const auto live = ElidePureEvaluations(graph, plan, {bytes, work});
        if (const auto* error = std::get_if<EvaluationFailure>(&live)) return *error;
        const auto cost = std::get<EvaluationLivenessCost>(live);
        admit(cost.bytes, 1); step(cost.work);
      }
      for (std::size_t i = 0; i < plan.literals->repeated_immediates.size(); ++i) {
        step();
        if (plan.literals->repeated_immediates[i]) plan.operations[i].kind = EvaluationKind::kElidedPure;
      }
      for (const auto& object : plan.literals->objects) {
        step();
        if (object.form == LiteralForm::kStatements) continue;
        if (flow == EvaluationFlow::kNormal) literal_allocations[object.allocation.value] = 1;
        else pinned[object.allocation.value] = 1;
      }
      for (const auto id : plan.literals->definitions) {
        step();
        // Native literal RHSs belong to the allocation's separate interval.
        // Staged definitions remain statement roots; common operand scheduling
        // owns their RHS order and snapshots rather than blanket pinning.
        if (IsStagedLiteral(&*plan.literals, id)) continue;
        const auto rhs = ResolveEvaluationOperand(plan, graph.uses[graph.ops[id.value].first_use.value + 1].operand);
        if (const auto* value = std::get_if<analysis::ValueId>(&rhs))
          if (const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin))
            pinned[result->op.value] = 1;
      }
    }
    if (const auto* arrays = ArrayInitializations(plan)) {
      for (std::size_t i = 0; i < arrays->nested.size(); ++i) {
        step(); if (arrays->nested[i]) plan.operations[i] = {EvaluationKind::kNestedLiteral, arrays->nested[i], {}};
      }
      for (const auto& array : arrays->arrays) {
        // The verified private initialization is one native array expression.
        // Common use/reference and effect-order proofs select its consumer;
        // APPLY is not the only syntax that can consume that expression.
        // Preserve any enclosing literal's existing operand ownership pin.
        step(); literal_allocations[array.allocation.value] = 1;
      }
      for (const auto& item : arrays->steps) {
        step(); plan.operations[item.operation.value] = {item.value ? EvaluationKind::kInitializer : EvaluationKind::kArrayCursor, {}, {}};
        if (item.value) {
          const auto operand = ResolveEvaluationOperand(plan, graph.uses[item.value->value].operand);
          if (const auto* value = std::get_if<analysis::ValueId>(&operand))
            if (const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin)) pinned[result->op.value] = 1;
        }
      }
    }
    if (plan.literals && !plan.literals->nested.empty()) {
      for (std::size_t i = 0; i < plan.literals->nested.size(); ++i) {
        step(); if (plan.literals->nested[i])
          plan.operations[i] = {EvaluationKind::kNestedLiteral, plan.literals->nested[i], {}};
      }
    }
    TreeCheckBudget sequence_budget({bytes, work});
    const EvaluationSequence sequence(graph, plan, sequence_budget);
    admit(sequence_budget.Bytes(), 1); step(sequence_budget.Work());
    if (assignments) {
      TreeCheckBudget assignment_budget({bytes, work});
      BuildAssignmentValues(graph, plan, module_index.peers, sequence, assignment_budget, rejected_assignments);
      // The availability proof and observation census have ended. Only
      // the two published use/producer columns survive into scheduling.
      admit(plan.assignment_values.capacity(), sizeof(std::optional<analysis::OpId>));
      admit(plan.assignment_consumers.capacity(), sizeof(std::optional<analysis::UseId>));
      step(assignment_budget.Work());
    }
    if (assignment_proposal && !plan.assignment_values.empty()) *assignment_proposal = AssignmentProposal::kPending;
    if (has_object_rest) {
      TreeCheckBudget rest_budget({bytes, work});
      auto proof = BuildObjectRests(graph, plan, rest_budget);
      Require(!proof.entries.empty(), Error::kOwnership);
      const auto prior = rest_budget.ActiveBytes();
      auto retained = std::allocate_shared<ObjectRestPlan>(
          RecoveryAllocator<ObjectRestPlan>{rest_budget}, std::move(proof));
      retained->allocated_bytes += rest_budget.ActiveBytes() - prior;
      plan.object_rest = std::move(retained);
      PinObjectRests(plan, pinned, rest_budget);
      admit(rest_budget.Bytes(), 1);
      step(rest_budget.Work());
    }
    if (postfix) {
      TreeCheckBudget numeric({bytes, work}); BuildNumericUpdates(graph, plan, numeric);
      admit(numeric.ActiveBytes(), 1); step(numeric.Work());
    }
    const auto before_postfix = bytes;
    if (postfix) {
      // Readers of each value through register copies: live uses by non-copy
      // owners, chained by the operand's alias root in use order (one pass).
      std::vector<std::optional<analysis::UseId>> readers, next_reader;
      std::optional<EffectOrder> numeric_order;
      if (flow == EvaluationFlow::kPhased) {
        auto built = BuildEffectOrder(graph, {bytes, work});
        if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&built)) {
          if (*error == analysis::ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
          if (*error == analysis::ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
          return Error::kInvalidGraph;
        }
        numeric_order = std::get<EffectOrder>(std::move(built));
        admit(numeric_order->allocated_bytes, 1); step(numeric_order->work);
      }
      admit(graph.values.size(), sizeof(std::optional<analysis::UseId>)); readers.resize(graph.values.size());
      admit(readers.capacity() - graph.values.size(), sizeof(std::optional<analysis::UseId>));
      admit(graph.uses.size(), sizeof(std::optional<analysis::UseId>)); next_reader.resize(graph.uses.size());
      admit(next_reader.capacity() - graph.uses.size(), sizeof(std::optional<analysis::UseId>));
      for (std::size_t u = graph.uses.size(); u-- > 0;) {
        step(); const auto& use = graph.uses[u];
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        const auto* value = std::get_if<analysis::ValueId>(&use.operand);
        if (use.life != analysis::ValueLife::kLive || !value ||
            (owner && plan.operations[owner->value].kind == EvaluationKind::kAlias)) continue;
        const auto root = plan.aliases.empty() ? *value : plan.aliases[value->value];
        next_reader[u] = readers[root.value]; readers[root.value] = analysis::UseId{static_cast<std::uint32_t>(u)};
      }
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        // `o.m(i++)`: the old value has one later consumer in this block; the
        // new value is the scratch the postfix expression already updated.
        step(); const analysis::OpId inc{static_cast<std::uint32_t>(i)};
        const auto unset = [&](std::size_t id) {
          const auto kind = plan.operations[id].kind;
          return !pinned[id] && (kind == EvaluationKind::kRoot || kind == EvaluationKind::kRemoved);
        };
        const auto skipped = [&](analysis::OpId id) {
          return std::binary_search(postfix_skip.begin(), postfix_skip.end(), id,
              [](analysis::OpId a, analysis::OpId b) { return a.value < b.value; });
        };
        if (!unset(i) || skipped(inc)) continue;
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
              step();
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
                step();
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
            step(); const auto& use = graph.uses[at->value];
            const auto* owner = std::get_if<analysis::OpId>(&use.owner);
            if (owner && *owner == cell->update) continue;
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
        const auto source = PostfixSource(graph, plan, inc);
        if (!source || !unset(source->value)) continue;
        std::size_t others = 0; bool later = true; std::uint32_t consumer = 0, consumer_use = 0;
        for (auto at = readers[graph.ops[source->value].result->value]; at; at = next_reader[at->value]) {
          step(); const auto& use = graph.uses[at->value];
          if (*at == graph.ops[i].first_use) continue;
          const auto* owner = std::get_if<analysis::OpId>(&use.owner);
          ++others;
          later &= owner && (numeric_order ? numeric_order->Before(graph, inc,
              graph.ops[owner->value].block, graph.ops[owner->value].order) :
              graph.ops[owner->value].block == graph.ops[i].block && graph.ops[owner->value].order > graph.ops[i].order);
          if (owner) { consumer = graph.ops[owner->value].order; consumer_use = at->value; }
        }
        // Reads of the new value follow the old value's consumer, which writes it.
        // Phased proposals are checked against actual native successful-write
        // dominance by VerifyNumericUpdateRecovery, including catch saves. Raw
        // block order cannot stand in for the resulting expression's read order.
        for (auto at = readers[graph.ops[i].result->value]; at && later && !numeric_order; at = next_reader[at->value]) {
          step(); const auto& use = graph.uses[at->value];
          const auto* owner = std::get_if<analysis::OpId>(&use.owner);
          // The same consumer may read it as a later operand (`o.m(i++, i)`).
          if (owner && graph.ops[owner->value].block == graph.ops[i].block && (graph.ops[owner->value].order < consumer ||
              (graph.ops[owner->value].order == consumer && at->value < consumer_use))) later = false;
        }
        if (others == 1 && later) {
          plan.operations[i] = {EvaluationKind::kPostfixUpdate, {}, {}};
          if (postfix_marked) *postfix_marked = true;
        }
      }
    }
    // The postfix proof uses these readers and effect order only to place
    // ownership on existing plan rows. Its temporary columns have expired.
    bytes = before_postfix;
    TreeCheckBudget use_budget({bytes,work});
    visible = IndexEvaluationUses(graph,plan,module_index,literal_allocations,EvaluationMemberOwners(plan),
        plan.cells ? &*plan.cells : nullptr,plan.receiver_guards,use_budget);
    admit(use_budget.Bytes(),1); step(use_budget.Work());
    const auto allocation_marks = literal_allocations.capacity();
    decltype(literal_allocations){}.swap(literal_allocations);
    bytes += allocation_marks * sizeof(std::uint8_t);
    const auto register_normal_inline = [&](analysis::OpId producer, analysis::UseId use) {
      if (plan.normal_expressions.empty()) {
        admit(graph.ops.size(), sizeof(std::optional<analysis::UseId>)); step(graph.ops.size());
        plan.normal_expressions.resize(graph.ops.size());
        admit(plan.normal_expressions.capacity() - graph.ops.size(), sizeof(std::optional<analysis::UseId>));
      }
      plan.normal_expressions[producer.value] = use;
    };
    admit(graph.ops.size(), sizeof(EffectInterval)); step(graph.ops.size());
    std::vector<EffectInterval> groups(graph.ops.size());
    admit(groups.capacity() - graph.ops.size(), sizeof(EffectInterval));
    // Normal eager scheduling already knows each expression's effect suffix.
    // A native field can own consecutive discarded expression roots between
    // its previous commit (or allocation) and its available RHS. Extend the
    // allocation's interval so the enclosing operand scheduler consumes it
    // at the exact call/assignment position.
    TreeCheckBudget field_budget({bytes, work});
    std::vector<std::optional<analysis::OpId>> field_owners, field_commits;
    std::vector<std::uint8_t> blocked_fields;
    std::vector<std::size_t> discarded_start;
    std::vector<analysis::OpId> prefix_end;
    std::vector<std::optional<analysis::UseId>> first_saved_arguments;
    const auto index_prefix_ends = [&] {
      if (!prefix_end.empty()) return;
      field_budget.Array(discarded_start, graph.ops.size() + 1);
      field_budget.Array(prefix_end, graph.ops.size() + 1);
    };
    if (flow == EvaluationFlow::kNormal && plan.literals) {
      for (const auto& object : plan.literals->objects) {
        field_budget.Step();
        if (object.form != LiteralForm::kExpression || NestedLiteralUse(plan, object.allocation)) continue;
        if (field_owners.empty()) {
          field_budget.Array(field_owners, graph.ops.size());
          field_budget.Array(field_commits, graph.ops.size());
          field_budget.Array(blocked_fields, graph.ops.size());
          index_prefix_ends();
        }
        field_commits[object.allocation.value] = plan.literals->definitions[object.first + object.count - 1];
        for (const auto field : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
          field_budget.Step();
          field_owners[field.value] = object.allocation;
        }
      }
    }
    std::size_t next_op = 0;
    for (std::size_t group = 0; group < sequence.Groups(); ++group) {
      const auto end = sequence.End(group);
      step();
      std::uint32_t serial = 0;
      std::uint32_t last_discarded = 0;
      std::uint32_t last_argument_effect = 0;
      std::optional<analysis::OpId> last_argument_store;
      std::size_t pending_reference_end = 0;
      for (auto cursor = next_op; cursor < end; ++cursor) {
        step();
        const auto index = sequence.At(cursor).value;
        witness.At(plan, {index}, EvaluationObligation::kPlan);
        const auto& op = graph.ops[index];
        if(op.life==analysis::ValueLife::kLive&&std::holds_alternative<analysis::ValueConcurrentNotification>(op.operation)) {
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
        if (std::holds_alternative<analysis::ValueGuard>(op.operation) &&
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
        const auto shape = DescribeEvaluation(op.operation);
        if (const auto error = CheckArgumentSnapshot(graph, op)) return *error;
        if (!shape) {
          witness.Edit().plan_cause = EvaluationShapeError::kMissingShape;
          throw EvaluationFailure{Error::kUnsupportedOperation, witness.Get()};
        }
        Require(op.use_count == shape->Count() && shape->expression == op.result.has_value(),
                Error::kInvalidGraph);
        auto& placement = plan.operations[index];
        if (!IsReceiverField(graph, op, plan.aliases) && !IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, {static_cast<std::uint32_t>(index)}) && IsLiteralDefinition(op.operation)) {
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
                field_budget.Array(fields.fields, graph.ops.size());
                field_budget.Array(fields.prefix_fields, graph.ops.size());
                field_budget.Array(fields.commits, graph.ops.size());
                field_budget.Admit(graph.ops.size(), sizeof(analysis::OpId));
                fields.prefixes.reserve(graph.ops.size());
                field_budget.Admit(fields.prefixes.capacity() - graph.ops.size(), sizeof(analysis::OpId));
              }
              const auto first = fields.prefixes.size();
              auto end = serial;
              while (end > group.end) {
                field_budget.Step();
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
                field_budget.Step();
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
          step();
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
            field_budget.Step();
            const analysis::UseId use{op.first_use.value + ordinal - 1};
            if (!EagerCallArgument(op, graph.uses[use.value])) continue;
            if (const auto save = ArgumentLiteralSave(graph, plan, use, field_budget)) {
              if (first_saved_arguments.empty())
                field_budget.Array(first_saved_arguments, graph.ops.size());
              first_saved_arguments[save->value] = use;
            }
          }
        }
        std::optional<analysis::OpId> receiver_check;
        std::optional<analysis::UseId> receiver_argument;
        for (std::uint32_t ordinal = op.use_count; ordinal != 0; --ordinal) {
          step();
          const analysis::UseId use{op.first_use.value + ordinal - 1};
          const auto& occurrence = graph.uses[use.value];
          if (TemplateHidden(plan, use)) continue;
          if (const auto error = CheckEvaluationUse(graph, occurrence, *shape, ordinal - 1)) return *error;
          own_operand(use);
          if (!callee || !expected || !EagerCallArgument(op, occurrence)) continue;
          // The literal's own argument can save it at the suffix boundary
          // after later argument effects have been accounted for.
          const auto saved = first_saved_arguments.empty()
              ? std::nullopt : ArgumentLiteralSave(graph, plan, use, field_budget);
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
            field_budget.Step();
            const auto prefix = prefix_at(expected);
            const auto interval = groups[prefix.value];
            if (interval.end != expected || !interval.count || !sequence.Before(*callee, prefix) ||
                !sequence.Before(prefix, {index}) || prefixes.Owns(prefix) || LiteralFieldPrefix(plan, prefix)) break;
            const auto receiver = lexical_receiver_checks.empty() ? std::nullopt :
                ReceiverArgumentLoad(graph, plan, prefix);
            if (receiver) {
              if (receiver_check != prefix) {
                receiver_check = prefix;
                receiver_argument = FirstReceiverArgumentUse(graph, plan, *receiver, prefix, field_budget);
              }
              if (receiver_argument != use) break;
              const auto load = groups[receiver->value];
              if (!load.count || load.end + interval.count != expected ||
                  !sequence.Before(*callee, *receiver) || !sequence.Before(*receiver, prefix) ||
                  prefixes.Owns(*receiver) || LiteralFieldPrefix(plan, *receiver)) break;
            } else if (!ArgumentWriteEffect(graph, plan, prefix) &&
                !(statement_prefix ? LinearArgumentEffect(graph.ops[prefix.value], plan.operations[prefix.value]) :
                         NormalDiscardedExpression(graph.ops[prefix.value], plan.operations[prefix.value])) &&
                !(at_save(expected) && ArgumentSnapshotReadsFollow(graph, plan, prefix, use, field_budget)) &&
                !(later && ArgumentPrefixSnapshot(graph, plan, *later,
                    [&](analysis::OpId save) { return save == prefix; }, field_budget) &&
                    ArgumentSnapshotReadsFollow(graph, plan, prefix, use, field_budget))) break;
            if (prefixes.operands.empty()) {
              field_budget.Array(prefixes.operands, graph.uses.size());
              field_budget.Array(prefixes.owners, graph.ops.size());
              field_budget.Admit(graph.ops.size(), sizeof(analysis::OpId));
              prefixes.roots.reserve(graph.ops.size());
              field_budget.Admit(prefixes.roots.capacity() - graph.ops.size(), sizeof(analysis::OpId));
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
            field_budget.Step(count);
            std::reverse(prefixes.roots.begin() + first, prefixes.roots.end());
            prefixes.operands[use.value] = {first, count};
          }
        }
        if (sequence.Ordered(op)) {
          ++serial; ++effects;
          // Only a paired read owns the second original guard event. An
          // initialized read remains one effect; no synthetic guard epoch.
          if (std::holds_alternative<analysis::ValueModuleRead>(op.operation) &&
              !module_index.peers.empty() && module_index.peers[index]) { ++serial; ++effects; }
        }
        groups[index] = {effects, effects ? serial : 0};
        if (flow != EvaluationFlow::kNormal || !effects) continue;
        if (plan.receiver_uses == ReceiverUses::kMemberReference &&
            visible_uses.first && !visible_uses.multiple &&
            (std::holds_alternative<analysis::ValueNamedRead>(op.operation) ||
             std::holds_alternative<analysis::ValuePropertyRead>(op.operation))) {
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
             (std::holds_alternative<analysis::ValueSuperCheck>(op.operation) &&
              std::ranges::binary_search(lexical_receiver_checks, analysis::OpId{index}) &&
              ReceiverArgumentLoad(graph, plan, {index})));
        if ((field_commits.empty() || !field_commits[index]) && (discarded || argument_effect)) {
          // A gap in the event clock, including a guard or environment
          // boundary, ends the discarded suffix even when no syntax is built.
          // A pure syntax parent can still own throwing operands.
          field_budget.Step();
          index_prefix_ends();
          Require(serial < prefix_end.size(), Error::kInvalidGraph);
          prefix_end[serial] = {index};
          last_argument_effect = serial;
          if (!op.result && !std::holds_alternative<analysis::ValueSuperCheck>(op.operation))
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
    const auto saved_argument_bytes = first_saved_arguments.capacity() * sizeof(first_saved_arguments.front());
    decltype(first_saved_arguments){}.swap(first_saved_arguments);
    field_budget.Release(saved_argument_bytes);
    admit(field_budget.Bytes(), 1); step(field_budget.Work());
    const auto interval_bytes = groups.capacity() * sizeof(EffectInterval);
    decltype(groups){}.swap(groups);
    bytes += interval_bytes;
    witness.Reset();
    Require(next_op == graph.ops.size(), Error::kInvalidGraph);
    if (flow == EvaluationFlow::kPhased) {
      TreeCheckBudget arm_budget({bytes, work});
      plan.literal_arm_inputs =
          IndexLiteralArmInputs(graph, plan, arm_budget);
      for (std::size_t i = 0; i < plan.literal_arm_inputs.size(); ++i) {
        arm_budget.Step();
        if (!plan.literal_arm_inputs[i]) continue;
        pinned[i] = 0;
        visible[i] = {plan.literal_arm_inputs[i], false};
        plan.operations[i] = {
            EvaluationKind::kPhiInput, plan.literal_arm_inputs[i], {}};
      }
      admit(plan.literal_arm_inputs.capacity(), sizeof(std::optional<analysis::UseId>));
      step(arm_budget.Work());
    }
    if (plan.phis) {
      // Every producer uses the same original-edge ownership proof, including
      // checked module reads. Their TDZ event and catch staging remain part of
      // the independently verified pair, not a producer-specific root pin.
      TreeCheckBudget phi_budget({bytes, work});
      const auto literal_ends = plan.literals ? IndexPhiLiteralEnds(graph, *plan.literals, phi_budget) :
          std::vector<std::optional<analysis::OpId>>{};
      const auto phi_inputs = IndexPhiExpressionInputs(graph, *plan.phis, module_index.peers,
          literal_ends, phi_budget, plan.aliases, &plan, exception_regions);
      // These two indexes die after proposal placement. The child
      // allowance already covered them and their simultaneous scratch.
      step(phi_budget.Work());
      for (std::size_t i = 0; i < phi_inputs.size(); ++i) {
        step();
        // The raw edge can own an expression only if source publication has
        // no other observation, including any native completion payload.
        if (!phi_inputs[i] || pinned[i] || visible[i].multiple || visible[i].first != phi_inputs[i]) continue;
        auto& placement = plan.operations[i];
        if (placement.kind != EvaluationKind::kRoot) continue;
        placement = {EvaluationKind::kPhiInput, phi_inputs[i], {}};
      }
    }
    if (flow == EvaluationFlow::kNormal) {
      TreeCheckBudget logical_budget({bytes, work});
      // Use-site assignments are independent of phi/predicate syntax. A later
      // logical LHS proof may supersede the provisional snapshot using the
      // original forest, without losing any other retained observation.
      witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
      BuildPredicateSnapshots(graph, plan, logical_budget, visible, &class_keys);
      const auto inputs = FindLogicalLeftInputs(graph, plan, logical_budget);
      for (std::size_t i = 0; i < inputs.size(); ++i) {
        step(); if (inputs[i] && !pinned[i])
          plan.operations[i] = {EvaluationKind::kLogicalLeft, inputs[i], {}};
      }
      CommitPredicateSnapshots(graph, plan, logical_budget, &class_keys);
      admit(logical_budget.Bytes(), 1); step(logical_budget.Work());
    }
    if (flow == EvaluationFlow::kPhased) {
      // Only guarded member calls split across phase blocks (`o.cb?.(v)`).
      TreeCheckBudget snapshot_budget({bytes, work});
      witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
      BuildPredicateSnapshots(graph, plan, snapshot_budget, visible);
      admit(snapshot_budget.Bytes(), 1); step(snapshot_budget.Work());
    }
    if (flow == EvaluationFlow::kNormal) {
      // Selection intervals consume the original Set as the value-producing
      // argument. Publish its member-update certificate before planning them.
      TreeCheckBudget members({bytes, work});
      BuildMemberUpdates(graph, plan, members);
      admit(members.Bytes(), 1); step(members.Work());
    }
    const ClosedPureOperands closed_operands{visible, pinned};
    if (flow == EvaluationFlow::kNormal && plan.phis) {
      TreeCheckBudget logical_budget({bytes, work});
      witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
      BuildLogicalValues(graph, plan, logical_budget, module_index.peers, class_keys, closed_operands);
      admit(logical_budget.Bytes(), 1); step(logical_budget.Work());
    }
    if (flow == EvaluationFlow::kNormal) {
      // Closed pure values need no local storage merely because a block was
      // split or laid out backwards. Keep original single-use ownership and
      // the same source origin; this never moves a context read or effect.
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        step();
        const auto use = closed_operands.Use(graph, plan, {static_cast<std::uint32_t>(i)});
        if (!use) continue;
        if (plan.closed_expressions.empty()) {
          admit(graph.ops.size(), sizeof(std::optional<analysis::UseId>)); step(graph.ops.size());
          plan.closed_expressions.resize(graph.ops.size());
          admit(plan.closed_expressions.capacity()-graph.ops.size(), sizeof(std::optional<analysis::UseId>));
        }
        plan.closed_expressions[i] = use;
        plan.operations[i] = {EvaluationKind::kInline, use, {}};
      }
    }
    if (flow == EvaluationFlow::kPhased) {
      const auto expressions = BuildPhaseExpressions(graph, plan, {bytes, work}, class_keys, lexical_receiver_checks);
      if (const auto* error = std::get_if<EvaluationFailure>(&expressions)) return *error;
      // Only argument prefixes outlive corridor scheduling. Its private
      // indexes and provisional expression partition have ended.
      admit(plan.argument_prefixes.RetainedBytes(), 1);
      step(std::get<PhaseEvaluationCost>(expressions).work);
      TreeCheckBudget selection_budget({bytes, work});
      try {
        bool guarded_argument = false;
        {
          const auto selected = BuildPhaseSelectionOperands(graph, plan, selection_budget, guarded_argument,
              repeated_immediates);
          if (const auto* error = std::get_if<Error>(&selected)) {
            step(selection_budget.Work());
            measured = true;
            return EvaluationFailure{*error, witness.Get()};
          }
          const auto& initial = std::get<InitialPhaseSelections>(selected);
          BuildInitialStagedOperands(graph, plan, selection_budget, initial);
          guarded_argument &= !plan.phase_selections.empty();
          selection_budget.Release(initial.member_arguments.capacity() * sizeof(std::uint32_t) +
              initial.staged_arguments.capacity() * sizeof(StagedArgumentDemand));
        }
        witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
        ComposePhaseExpressions(graph, plan, selection_budget);
        witness.Reset(); witness.Obligation(EvaluationObligation::kProjection);
        // A guarded suffix of an eager argument needs the checked composer
        // to replay the whole call, including the original earlier mutation.
        const bool checked_suffix = !plan.phase_references.empty() &&
            std::any_of(plan.guarded_reads.begin(), plan.guarded_reads.end(), [&](const auto& pair) {
              selection_budget.Step();
              const auto use = plan.phase_references[pair.read.value];
              if (!use) return false;
              const auto& occurrence = graph.uses[use->value];
              const auto* owner = std::get_if<analysis::OpId>(&occurrence.owner);
              return owner && occurrence.role == analysis::OperandRole::kArgument &&
                  !std::holds_alternative<analysis::ValueInvoke>(graph.ops[owner->value].operation);
            });
        if (checked_suffix) BuildMemberUpdates(graph, plan, selection_budget);
        ComposeCheckedCalls(graph, plan, selection_budget);
        if (!checked_suffix) BuildMemberUpdates(graph, plan, selection_budget);
        if (!MemberUpdates(plan).updates.empty()) {
          // A native update can supply an earlier operand of a selection
          // that could not consume its raw Get/Set during initial discovery.
          if (MemberUpdates(plan).revisit_argument_selections)
            RefreshPhaseSelectionExecutions(graph, plan, selection_budget, true);
          ComposePhaseExpressions(graph, plan, selection_budget);
        }
        const auto compose_references = [&](bool project_native_fields) {
          BuildComposedSelectionOperands(graph, plan, selection_budget);
          // Native fields can supply a complete operand of the enclosing
          // Reference. Publish their ordering before replay consumes it.
          if (project_native_fields) ComposeNativeLiteralFields(graph, plan, selection_budget);
          if (!ComposeNestedPhaseReferences(graph, plan, selection_budget, guarded_argument)) return false;
          BuildComposedSelectionOperands(graph, plan, selection_budget);
          return true;
        };
        // Close provable nested calls before a field forest retains their
        // separate callee and argument saves as statement prefixes.
        const bool composed_references = compose_references(true);
        const bool unplaced_fields = BuildLiteralFieldForests(graph, plan, selection_budget);
        const auto compose_fields = [&] {
          BuildPhasedObjectOperands(graph, plan, selection_budget);
          if (!plan.literal_fields.objects.empty())
            RefreshPhaseSelectionExecutions(graph, plan, selection_budget, true);
          ComposePhaseExpressions(graph, plan, selection_budget);
        };
        const bool checked_fields = std::any_of(plan.checked_compositions.begin(), plan.checked_compositions.end(),
            [&](analysis::OpId root) {
              selection_budget.Step();
              return IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, root);
            });
        const bool field_composition = !plan.literal_fields.objects.empty() || checked_fields;
        if (field_composition) {
          compose_fields();
          // New field ownership can expose another Reference interval.
          if (compose_references(false) && unplaced_fields) {
            BuildLiteralFieldForests(graph, plan, selection_budget);
            if (!plan.literal_fields.objects.empty()) {
              compose_fields();
              BuildComposedSelectionOperands(graph, plan, selection_budget);
            }
          }
        }
        // A later Reference or field proof may have closed additional RHSs.
        if (composed_references || field_composition) ComposeNativeLiteralFields(graph, plan, selection_budget);
        if (retain_arrays) {
          BuildRetainedLiteralCommits(graph, plan, selection_budget, visible, phased_dominators.Get());
          // A proved retained write removes its array from the native trial.
          // Retry only after that changed premise and where the final
          // storage check would otherwise refuse a pending construction.
          if (literal_retry && literal_retry->retained_native == RetainedNativeFields::kRetry &&
              !plan.retained_literal_definitions.empty() &&
              std::ranges::any_of(plan.literals->objects, [&](const ObjectInit& object) {
                selection_budget.Step();
                return needs_native_storage(object);
              }))
            ComposeNativeLiteralFields(graph, plan, selection_budget);
        }
        try {
          plan.exception_emission = BuildExceptionCopyEmission(graph, plan, selection_budget);
        } catch (Error error) {
          // This pass charges its complete failed proof through selection_budget.
          // Other failed subpasses may omit partial cost: reserve their full grant.
          measured = error == Error::kCatchState;
          throw;
        }
      } catch (...) {
        admit(selection_budget.Bytes(), 1); step(selection_budget.Work()); throw;
      }
      admit(selection_budget.Bytes(), 1); step(selection_budget.Work());
      bytes += phased_dominators.Bytes();
      phased_dominators = {};
    }
    const auto normalized = BuildIntegerNaNs(graph, plan, {bytes, work});
    if (const auto* error = std::get_if<EvaluationFailure>(&normalized)) return *error;
    const auto normalization_cost = std::get<IntegerNaNCost>(normalized);
    admit(normalization_cost.bytes, 1); step(normalization_cost.work);
    // An unplaced assignment proposal needs a rebuild, not a full verifier
    // failure charged as its entire allowance. All preceding passes succeeded,
    // so this census can report exact work without hiding failed subpass work.
    // VerifyAssignmentValues independently repeats this placement obligation.
    const auto assignment_placed = [&](std::size_t store, analysis::UseId consumer) {
      const auto& placement = plan.operations[store];
      return placement.kind == AssignmentResultKind(graph.uses[consumer.value]) &&
          placement.consumer == consumer && !placement.temporary;
    };
    for (std::size_t i = 0; i < plan.assignment_consumers.size(); ++i) {
      step();
      const auto consumer = plan.assignment_consumers[i];
      if (consumer && !assignment_placed(i, *consumer)) {
        if (unplaced_assignments && plan.assignment_consumers.size() <= work) {
          // The attempt is already rejected. Reuse its assignment column to
          // carry exact exclusions, and retry only if some placements survived.
          bool has_placed = false;
          for (std::size_t store = 0; store < plan.assignment_consumers.size(); ++store) {
            step();
            auto& use = plan.assignment_consumers[store];
            if (use && assignment_placed(store, *use)) { use.reset(); has_placed = true; }
          }
          if (has_placed) *unplaced_assignments = std::move(plan.assignment_consumers);
        }
        if (assignment_proposal) *assignment_proposal = AssignmentProposal::kUnplaced;
        measured = true;
        return EvaluationFailure{Error::kOwnership, witness.Get()};
      }
    }
    // A proposed postfix must deliver its old value to the original operand.
    // Keep unplaced candidates until result saves have had a chance to prove
    // an expression crossing different exception snapshots.
    if (postfix_marked && *postfix_marked && postfix_unplaced) {
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        step(); const analysis::OpId id{static_cast<std::uint32_t>(i)};
        if (plan.operations[i].kind == EvaluationKind::kPostfixUpdate) {
          const auto source = PostfixSource(graph, plan, id);
          if (!source || plan.operations[source->value].kind != EvaluationKind::kInline) postfix_unplaced->push_back(id);
        } else if (const auto cell = CellPostfixAt(graph, plan, id);
            cell && plan.operations[cell->update.value].kind == EvaluationKind::kCellUpdate &&
            plan.operations[i].kind != EvaluationKind::kInline) postfix_unplaced->push_back(cell->update);
      }
    }
    if (flow == EvaluationFlow::kNormal && plan.literals) {
      TreeCheckBudget literal_budget({bytes, work});
      BuildRetainedLiteralCommits(graph, plan, literal_budget, visible, nullptr, &class_keys);
      admit(literal_budget.Bytes(), 1); step(literal_budget.Work());
    }
    if (plan.literals) {
      // Both flow domains have finished projecting native definitions.
      // An unresolved projection can retry with the actual work remaining.
      TreeCheckBudget literal_storage({bytes, work});
      for (const auto& object : plan.literals->objects) {
        literal_storage.Step();
        if (!needs_native_storage(object)) continue;
        step(literal_storage.Work());
        auto evidence = EvaluationAt(graph, plan, object.allocation, EvaluationObligation::kProjection);
        evidence.plan_cause = LiteralError::kDefinition;
        evidence.input_check = EvaluationInputCheck::kLiteralStagedStorage;
        if (literal_retry) literal_retry->native_after_retention = !plan.retained_literal_definitions.empty();
        if (literal_retry && plan.exceptions) {
          for (const auto& slot : plan.exceptions->staging) {
            step();
            if (!slot) continue;
            literal_retry->uniform_catch = true;
            break;
          }
        }
        if (literal_retry && object.indexed_first && !plan.logical_values.empty()) {
          const auto fields = std::span(plan.literals->indexed_commits).subspan(*object.indexed_first, object.count - 1);
          for (const auto& field : fields) {
            step();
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
        measured = true;
        return EvaluationFailure{Error::kUnsupportedOperation, evidence};
      }
      step(literal_storage.Work());
    }
    if (literal_retry && phased_prefixes == PhasePrefixDomain::kPredicate &&
        plan.phase_selection_placement != PhaseSelectionPlacement::kStatements && HasArraySelections(plan)) {
      // A private array names the exact input that must have a sealed
      // selection before its ordered span can be replayed. The expanded
      // domain can prove additional effects inside the original arms.
      for (const auto input : ArrayInitializations(plan)->selection_order) {
        step();
        const auto value = SelectedArrayInput(plan, input);
        Require(value.has_value(), Error::kOwnership);
        const auto branch = plan.logical_values.empty() ? std::nullopt : plan.logical_values[value->value];
        const auto* selected = branch ? FindPhaseSelectionOperand(graph, plan, *branch) : nullptr;
        if (selected && selected->input == input) continue;
        const auto consumer = std::get<analysis::OpId>(graph.uses[input.value].owner);
        auto evidence = EvaluationAt(graph, plan, consumer, EvaluationObligation::kProjection);
        evidence.input_check = EvaluationInputCheck::kArrayOperandUse;
        evidence.use = input;
        evidence.value = value;
        literal_retry->expand_selection_domain = true;
        measured = true;
        return EvaluationFailure{Error::kOrder, evidence};
      }
    }
    return {};
  };
  try {
    // A retained proof is already live during early scheduling scratch.
    if (prepared_cells) admit(prepared_cells->allocated_bytes, 1);
    // Transfer the existing enumeration reservation at the handoff, before
    // the new candidate takes its own reference to the shared analysis.
    if (retained_for_in) admit(retained_for_in->allocated_bytes, 1);
    if (const auto failure = assemble()) return *failure;
    plan.allocated_bytes = (plan.member_updates ? plan.member_updates->allocated_bytes : 0) +
        plan.literal_fields.objects.capacity()*sizeof(LiteralFieldObject) +
        plan.literal_fields.fields.capacity()*sizeof(LiteralFieldRange) +
        plan.literal_fields.selections.capacity()*sizeof(LiteralFieldSelection) +
        plan.literal_fields.branches.capacity()*sizeof(std::size_t) +
        plan.literal_fields.selection_roots.capacity()*sizeof(analysis::OpId) +
        plan.argument_prefixes.RetainedBytes() +
        (plan.literal_fields.prefixes.capacity()+plan.literal_fields.nested.capacity())*sizeof(analysis::OpId) +
        (plan.literal_fields.prefix_fields.capacity()+plan.literal_fields.members.capacity()+plan.literal_fields.commits.capacity())*sizeof(std::optional<analysis::OpId>) +
        plan.literal_arm_inputs.capacity() *
            sizeof(std::optional<analysis::UseId>) +
        plan.checked_failures.capacity() * sizeof(GuardedCallFailure) +
        plan.call_route_refusals.capacity() * sizeof(CallRouteNote) +
        plan.repeated_argument_immediates.capacity() * sizeof(PhaseArgumentOperand) +
        plan.assignment_values.capacity() *
            sizeof(std::optional<analysis::OpId>) +
        plan.assignment_consumers.capacity() *
            sizeof(std::optional<analysis::UseId>) +
        plan.phase_children.capacity() * sizeof(std::optional<analysis::OpId>) +
        plan.phase_selection_controls.capacity() * sizeof(PhaseSelectionControl) +
        plan.normal_expressions.capacity() * sizeof(std::optional<analysis::UseId>) +
        plan.closed_expressions.capacity() *
            sizeof(std::optional<analysis::UseId>) +
        plan.phase_references.capacity() *
            sizeof(std::optional<analysis::UseId>) +
        plan.phase_prefixes.capacity() * sizeof(std::optional<analysis::OpId>) +
        (plan.phase_compositions.capacity() +
         plan.phase_reference_replays.capacity() +
         plan.checked_compositions.capacity()) *
            sizeof(analysis::OpId) +
        plan.phase_transports.capacity() *
            sizeof(std::optional<analysis::UseId>) +
        plan.phase_selections.capacity() * sizeof(PhaseSelectionOperand) +
        plan.integer_nans.capacity() * sizeof(NaNProjection) +
        plan.operations.capacity() * sizeof(OpEvaluation) +
        plan.logical_reference_routes.capacity() * sizeof(LogicalReferenceRoute) +
        plan.linear_reference_operands.capacity() * sizeof(std::optional<analysis::UseId>) +
        plan.joint_selection_uses.capacity() * sizeof(JointSelectionUse) +
        plan.saved_selections.capacity() * sizeof(analysis::ValueId) +
        plan.logical_values.capacity() * sizeof(std::optional<analysis::OpId>) +
        plan.construction_selections.capacity() * sizeof(ConstructionSelection) +
        plan.logical_objects.capacity() *
            sizeof(std::optional<analysis::OpId>) +
        plan.retained_literal_definitions.capacity() * sizeof(std::optional<analysis::OpId>) +
        plan.snapshot_operands.capacity() +
        plan.aliases.capacity() * sizeof(analysis::ValueId) +
        plan.functions.capacity() * sizeof(FunctionBinding) +
        plan.modules.capacity() * sizeof(ModuleEvaluation) +
        plan.guarded_reads.capacity() * sizeof(analysis::GuardedRead) +
        plan.guarded_peers.capacity() * sizeof(std::optional<GuardedReadPeer>) +
        plan.class_initializers.capacity() * sizeof(ClassInitializerCall) +
        plan.class_projection.allocated_bytes +
        plan.member_owners.capacity() * sizeof(std::optional<analysis::OpId>) +
        plan.object_definitions.capacity() * sizeof(MemberDefinitionSite) +
        plan.class_definitions.capacity() * sizeof(ClassDefinitionSite) +
        plan.class_prototype_reads.capacity() * sizeof(ClassPrototypeRead) +
        plan.receiver_guards.capacity() * sizeof(analysis::OpId) +
        (plan.phis ? plan.phis->allocated_bytes : 0) +
        (plan.literals ? plan.literals->allocated_bytes : 0) +
        (ArrayInitializations(plan)
             ? ArrayInitializations(plan)->allocated_bytes
             : 0);
    plan.allocated_bytes += plan.numeric_updates.capacity() * sizeof(std::optional<analysis::OpId>);
    if (plan.object_rest)
      plan.allocated_bytes += plan.object_rest->allocated_bytes;
    plan.allocated_bytes += plan.numeric_successors.capacity() * sizeof(std::optional<analysis::OpId>);
    for (const auto& call : plan.phase_selections)
      plan.allocated_bytes += (call.prefix.capacity() + call.trailing.capacity()) * sizeof(analysis::OpId) +
          call.condition_prefixes.capacity() * sizeof(ConditionPrefix) +
          call.ancestors.capacity() * sizeof(PhaseCallReference) +
          call.operands.capacity() * sizeof(PhaseArgumentOperand);
    if (plan.derived_protocol)
      plan.allocated_bytes += plan.derived_protocol->AllocatedBytes();
    if (plan.for_of && (!for_of || plan.for_of != for_of->ownership.CheckedEvaluation()))
      plan.allocated_bytes += plan.for_of->allocated_bytes;
    if (plan.for_in) plan.allocated_bytes += plan.for_in->allocated_bytes + plan.for_in_events->allocated_bytes;
    if (plan.self_order) plan.allocated_bytes += plan.self_order->AllocatedBytes();
    if (plan.cells) plan.allocated_bytes += plan.cells->allocated_bytes;
    if (plan.concurrent) plan.allocated_bytes += plan.concurrent->allocated_bytes;
    if (plan.holes) plan.allocated_bytes += plan.holes->allocated_bytes;
    if (plan.exceptions) plan.allocated_bytes += plan.exceptions->allocated_bytes;
    plan.allocated_bytes += plan.exception_emission.AllocatedBytes();
    if (plan.templates) {
      const auto& templates = *plan.templates;
      plan.allocated_bytes += sizeof(TemplateConstructions) +
          templates.sites.capacity() * sizeof(TemplateConstruction) +
          templates.owners.capacity() * sizeof(std::optional<analysis::OpId>) +
          templates.hidden.capacity() * sizeof(std::uint8_t);
      for (const auto& site : templates.sites) {
        step(); plan.allocated_bytes += site.quasis.capacity() * sizeof(TemplateQuasiSource) +
            site.events.capacity() * sizeof(analysis::OpId) +
            site.exceptions.capacity() * sizeof(TemplateExceptionPort);
      }
    }
    for (const auto& function : plan.functions) {
      step(); plan.allocated_bytes += function.captures.capacity() * sizeof(CellId);
    }
    for (const auto& proof : plan.joint_selection_uses) plan.allocated_bytes += proof.predicates.capacity()*sizeof(analysis::UseId);
    for (const auto& row : plan.literal_fields.selections)
      for (const auto& arm : row.selection.arms) plan.allocated_bytes += arm.roots.capacity()*sizeof(analysis::OpId);
    for (const auto& route : plan.logical_reference_routes) {
      step(); plan.allocated_bytes += (route.branches.capacity() + route.prefixes.capacity() +
          route.independent_prefixes.capacity()) * sizeof(analysis::OpId);
    }
    Require(plan.allocated_bytes <= budget.bytes, Error::kResourceLimit);
    if (postfix_unplaced && !postfix_unplaced->empty()) {
      if (flow == EvaluationFlow::kPhased && plan.exceptions && !plan.exceptions->slots.empty()) {
        plan.work = budget.work - work;
        const auto allowance = analysis::SemanticBudget{
            plan.allocated_bytes + std::min(bytes, budget.bytes - plan.allocated_bytes), budget.work};
        auto finalized = FinishResultSavedEvaluation(graph, std::move(plan), allowance, for_of, exception_regions);
        if (const auto* error = std::get_if<EvaluationFailure>(&finalized)) return *error;
        plan = std::get<EvaluationPlan>(std::move(finalized));
        work = budget.work - plan.work;
        if (plan.result_saved) {
          // The finalizer independently verified every remaining postfix
          // and adopted a complete schedule. Do not replay it a second time.
          postfix_unplaced->clear();
          measured = true;
          return plan;
        }
      }
      witness.At(plan, postfix_unplaced->front(), EvaluationObligation::kPlan);
      witness.Edit().placement = plan.operations[postfix_unplaced->front().value].kind;
      return EvaluationFailure{Error::kOwnership, witness.Get()};
    }
    const auto checked = VerifyEvaluationForFlow(
        graph, plan, {budget.bytes - plan.allocated_bytes, work}, flow, for_of, exception_regions);
    if (const auto* error = std::get_if<EvaluationFailure>(&checked)) return *error;
    step(std::get<std::uint64_t>(checked));
    plan.work = budget.work - work;
    measured = true;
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
    std::span<const MemberDefinitionSite> object_definitions,
    analysis::SemanticBudget budget, IncomingCells incoming, std::span<const FunctionBinding> functions,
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
    std::uint64_t* spent = nullptr, bool* exact_cost = nullptr,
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
  // Reserve two disjoint work allowances before trying an optional projection.
  // A failed subpass need not report partial work: its entire allowance remains
  // charged. The byte allowance is reused only after the failed plan is gone.
  const auto scan = static_cast<std::uint64_t>(graph.ops.size());
  if (scan > budget.work) return Error::kWorkLimit;
  if (!input.syntax) {
    EvaluationSyntaxCensus census;
    for (const auto& op : graph.ops) {
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto shape = DescribeEvaluation(op.operation);
      census.writes |= shape && shape->assignment_result.has_value();
      const auto* call = std::get_if<analysis::ValueInvoke>(&op.operation);
      census.calls_with_arguments |= call && call->arguments != 0;
      // The attempt proves the actual alias-resolved numeric update pairs.
      if (const auto* unary = std::get_if<analysis::ValueUnary>(&op.operation)) {
        census.conversions |= unary->op == analysis::UnaryOperator::kToNumeric;
        census.numeric_updates |= unary->op == analysis::UnaryOperator::kIncrement ||
                                  unary->op == analysis::UnaryOperator::kDecrement;
      }
    }
    input.syntax.emplace(census);
  }
  // Each optional proposal has a fixed share: one assignment fallback and
  // two postfix fallbacks (exclude unplaced updates, then exclude all).
  // Drop a proved-unplaceable assignment before retrying unrelated updates.
  const auto& syntax = *input.syntax;
  bool assignments = syntax.writes;
  const bool postfix = syntax.conversions && syntax.numeric_updates && syntax.calls_with_arguments;
  const std::uint64_t shares = 1 + (assignments ? 1 : 0) + (postfix ? 2 : 0);
  const auto allowance = (budget.work - scan) / (preferred_syntax ? 1 : shares);
  auto assignment_proposal = AssignmentProposal::kNone;
  bool marked = false;
  std::uint64_t cost = 0;
  bool precise = false;
  std::vector<analysis::OpId> unplaced;
  bool retried_assignments = preferred_syntax != nullptr;
  const auto attempt = [&](bool try_postfix, std::span<const analysis::OpId> skip_postfixes,
                           std::vector<analysis::OpId>* unplaced_postfixes) {
    const auto build = [&](analysis::SemanticBudget limit, std::span<const std::optional<analysis::UseId>> skip,
                          std::vector<std::optional<analysis::UseId>>* rejected) {
      return BuildEvaluationAttempt(
          graph, declarations, object_definitions, limit, incoming, functions, modules, flow,
          prepared_cells, input.checks, demands, initializers, closure_writes, definitions, receiver_guards,
          entry_demands, binding_demands, self_order, prototype_reads, array_source, assignments,
          &assignment_proposal, guarded, for_of, derived, phased_prefixes, selection_placement, staging,
          &cost, &precise, try_postfix, try_postfix ? &marked : nullptr, skip_postfixes, unplaced_postfixes,
          snapshot_aliases, cell_coverage, receiver_uses, exception_regions, iterator_proof, sendable_environments,
          class_storage, catch_bindings, literal_retry, class_input, repeated_immediates, skip, rejected,
          lexical_receiver_checks);
    };
    std::vector<std::optional<analysis::UseId>> rejected;
    auto result = build({budget.bytes, allowance}, {}, retried_assignments ? nullptr : &rejected);
    if (rejected.empty() || !precise || cost >= allowance) return result;
    const auto retained = rejected.capacity() * sizeof(rejected.front());
    if (retained >= budget.bytes) return result;
    // Recompute use ownership and effect suffixes with the original SSA and
    // only the failed proposals removed. Spend the unused part of this share;
    // the existing full fallback still has its allowance if this cannot prove.
    retried_assignments = true;
    const auto original_cost = cost;
    const bool original_marked = marked;
    assignment_proposal = AssignmentProposal::kNone;
    marked = false;
    auto selective = build({budget.bytes - retained, allowance - original_cost}, rejected, nullptr);
    cost += original_cost;
    if (auto* plan = std::get_if<EvaluationPlan>(&selective)) {
      plan->work += original_cost;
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
    if (spent) *spent = scan + cost;
    if (auto* plan = std::get_if<EvaluationPlan>(&result)) plan->work += scan;
    return result;
  }
  bool tried_postfix = postfix;
  auto result = attempt(postfix, {}, &unplaced);
  std::uint64_t used = 0, attempts = 1;
  for (bool selected_postfixes = false; std::holds_alternative<EvaluationFailure>(result) && marked;) {
    const auto error = std::get<EvaluationFailure>(result);
    if (error == Error::kResourceLimit || error == Error::kWorkLimit) {
      if (spent) *spent = scan + used + cost * (shares - attempts + 1);
      if (exact_cost) *exact_cost = precise;
      return result;
    }
    const bool discard_assignments = assignment_proposal == AssignmentProposal::kUnplaced;
    if (discard_assignments) assignments = false;
    used += allowance; ++attempts;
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
  const std::uint64_t left = shares - attempts + 1;
  if (auto* plan = std::get_if<EvaluationPlan>(&result)) {
    // Each remaining share also admits this same successful attempt at plan.work.
    plan->work = scan + used + plan->work * left;
    if (spent) *spent = plan->work;
    if (exact_cost) *exact_cost = true;
    if (settled_syntax && ((syntax.writes && !assignments) ||
        (postfix && (!tried_postfix || !unplaced.empty()))))
      settled_syntax->emplace(assignments, tried_postfix, std::move(unplaced));
    return result;
  }
  if (spent) *spent = scan + used + cost * left;
  if (exact_cost) *exact_cost = precise;
  const auto error = std::get<EvaluationFailure>(result);
  if (assignment_proposal == AssignmentProposal::kNone || error == Error::kResourceLimit || error == Error::kWorkLimit)
    return result;
  const auto rejected_work = precise ? cost : allowance;
  auto fallback = BuildEvaluationAttempt(
      graph, declarations, object_definitions, {budget.bytes, allowance}, incoming, functions, modules, flow,
      prepared_cells, input.checks, demands, initializers, closure_writes, definitions, receiver_guards,
      entry_demands, binding_demands, self_order, prototype_reads, array_source, false, nullptr,
      guarded, for_of, derived, phased_prefixes, selection_placement, staging, &cost, &precise,
      false, nullptr, {}, nullptr, snapshot_aliases, cell_coverage, receiver_uses, exception_regions, iterator_proof,
      sendable_environments, class_storage, catch_bindings, literal_retry, class_input, repeated_immediates, {},
      nullptr, lexical_receiver_checks);
  if (spent) *spent = scan + used + rejected_work + cost;
  if (exact_cost) *exact_cost = precise;
  if (auto* plan = std::get_if<EvaluationPlan>(&fallback)) {
    plan->work += scan + used + rejected_work;
    if (spent) *spent = plan->work;
    if (settled_syntax) settled_syntax->emplace(false, false, std::vector<analysis::OpId>{});
  }
  return fallback;
}
std::variant<EvaluationPlan, EvaluationFailure> FinishResultSavedEvaluation(
    const analysis::ValueProgram& graph, EvaluationPlan plan, analysis::SemanticBudget allowance,
    const ForOfEvaluationInput* for_of, const analysis::ExceptionRegions* exception_regions) {
  if (plan.work > allowance.work) return Error::kWorkLimit;
  if (plan.allocated_bytes > allowance.bytes) return Error::kResourceLimit;
  if (plan.result_saved) return plan;
  const auto base_bytes = plan.allocated_bytes;
  const auto pending_reference = [&](auto step) {
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      step();
      const analysis::OpId call{static_cast<std::uint32_t>(i)};
      if (NeedsMemberReference(graph, plan, call))
        if (const auto property = MemberProperty(graph, plan, call);
            property && !MemberReferenceInline(graph, plan, call, *property)) return true;
    }
    return false;
  };
  try {
    if (!pending_reference([&] {
      if (plan.work == allowance.work) throw Error::kWorkLimit;
      ++plan.work;
    })) return plan;
  } catch (Error error) { return error; }
  // Keep a downstream grant if a rejected sub-proof cannot report partial work.
  // No completed schedule is retried; source publication still runs fresh flow.
  const auto grant = (allowance.work - plan.work) / 2;
  TreeCheckBudget checked({allowance.bytes - base_bytes, grant});
  const auto restore = [&] {
    if (plan.result_saved) {
      plan.operations = std::move(plan.result_saved->original);
      plan.result_saved.reset(); plan.allocated_bytes = base_bytes;
    }
  };
  try {
    SavedLiteralFieldPrefixes fields(plan.literal_fields);
    // VerifyPhasedValueFlow's imported ABI has its invocation at block zero.
    // Arbitrarily numbered explicit proposals supply their entry separately.
    constexpr analysis::WorkBlockId kImportedEntry{};
    {
      const auto stages = BuildExceptionResultStages(graph, plan, kImportedEntry, checked, for_of);
      const auto proposal = PlanResultSavedExpressions(graph, plan, stages, checked);
      if (!proposal.roots.empty()) ApplyResultSavedExpressions(graph, plan, stages, proposal, checked);
    }
    if (plan.result_saved) {
      fields.Absorb(plan, checked);
      // The published plan retains only its checked schedule. The proposal
      // and its proof scratch have gone out of scope before full replay.
      checked.Release(checked.ActiveBytes() - (plan.allocated_bytes - base_bytes) - fields.RetainedBytes());
      bool adopted = false;
      const bool transfers_prefix = !plan.phase_prefixes.empty() &&
          std::ranges::any_of(plan.result_saved->composition.operands, [&](const auto& operand) {
            checked.Step();
            return plan.phase_prefixes[operand.producer.value].has_value();
          });
      if (plan.phase_selection_placement != PhaseSelectionPlacement::kStatements &&
          (transfers_prefix || pending_reference([&] { checked.Step(); }))) {
        // A completed inner Reference can unlock an outer one. Reserve work
        // to keep the original result composition if the joint proof refuses.
        const auto try_publication = [&](auto attempt, bool require_unplaced_reference = false) {
          auto grant = checked.Remaining();
          grant.work /= 2;
          TreeCheckBudget trial(grant);
          bool published = false;
          try {
            published = (!require_unplaced_reference || pending_reference([&] { trial.Step(); })) &&
                attempt(trial);
          } catch (const EvaluationFailure&) {
            trial.Step(trial.Remaining().work);
          } catch (Error) {
            trial.Step(trial.Remaining().work);
          } catch (TreeStructureError) {
            trial.Step(trial.Remaining().work);
          }
          checked.Step(trial.Work());
          if (published) checked.Admit(trial.ActiveBytes(), 1);
          return published;
        };
        SavedSelectionExposure exposure;
        const auto select = [&](TreeCheckBudget& trial) {
          return TryResultSavedSelections(graph, plan, trial, for_of, exception_regions,
              SavedSelectionReplay::kDiscover, exposure);
        };
        const auto extend = [&](TreeCheckBudget& trial) {
          return ExtendResultSavedSelections(graph, plan, trial, for_of, exception_regions, exposure);
        };
        plan.result_saved->selection_prefixes = true;
        adopted = try_publication(select);
        if (!adopted && transfers_prefix) {
          // A failed new selection must not discard the independently
          // provable saved-result composition and its prefix transfers.
          adopted = try_publication([&](TreeCheckBudget& trial) {
            return TryResultSavedSelections(graph, plan, trial, for_of, exception_regions,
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
        const auto verified = VerifyPhasedEvaluationPlan(graph, plan, checked.Remaining(), for_of, exception_regions);
        if (const auto* failure = std::get_if<EvaluationFailure>(&verified)) throw *failure;
        checked.Step(std::get<std::uint64_t>(verified));
      }
    }
    plan.allocated_bytes += fields.RetainedBytes();
    plan.allocated_bytes -= fields.ReplacedBytes();
    fields.Accept();
    plan.work += checked.Work() * 2;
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
  plan.work += grant; return plan;
}
}  // namespace
std::variant<EvaluationPlan, EvaluationFailure> BuildEvaluationPlan(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget,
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
  return BuildEvaluation(
      graph, declarations, object_definitions, budget, incoming, functions, modules, EvaluationFlow::kNormal,
      demands, initializers, closure_writes, definitions, receiver_guards,
      entry_demands, self_order, prototype_reads, arrays, {}, nullptr, derived, PhasePrefixDomain::kPredicate,
      PhaseSelectionPlacement::kExpression, ExceptionStageDomain::kOriginal, nullptr, nullptr, binding_demands,
      {}, cell_coverage, receiver_uses, nullptr, nullptr, {}, ClassStorageSource::kExplicit,
      CatchPhiBindings::kPreserve, nullptr, class_input, {}, lexical_receiver_checks);
}
std::variant<EvaluationPlan, EvaluationFailure> BuildPhasedEvaluationPlan(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget, IncomingCells incoming,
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
    std::span<const analysis::OpId> lexical_receiver_checks, std::span<const IncomingCell> entry_demands) {
  const MethodPerformanceScope performance(MethodPhase::kEvaluation);
  const analysis::PhasedAvailabilityScope availability(graph, budget);
  const ScopedExceptionLayout catch_layout(graph, exception_regions);
  const ScopedForInPlan enumeration(graph);
  budget.bytes -= availability.Bytes();
  std::shared_ptr<const ForOfEvaluationPlan> iterator_proof;
  // All retry lanes in this call use the same graph, entry/capture demands,
  // closure writes, and deferred declarations. Each plan still verifies
  // how its distinct schedule consumes those facts.
  std::shared_ptr<const CellEvaluation> prepared_cells;
  std::optional<EvaluationSyntaxChoices> settled_syntax;
  EvaluationInputFacts checked_input;
  auto remaining = budget;
  remaining.work -= availability.Work();
  const auto member_references_inline = [&](const EvaluationPlan& plan, std::uint64_t& work) {
    work -= graph.ops.size();
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      const analysis::OpId call{i};
      if (!NeedsMemberReference(graph, plan, call)) continue;
      if (const auto property = MemberProperty(graph, plan, call);
          property && !MemberReferenceInline(graph, plan, call, *property)) return false;
    }
    return true;
  };
  {
    std::uint64_t original_work = 0;
    LiteralProjectionRetry original_retry;
    auto original = BuildEvaluation(graph, declarations, object_definitions, remaining, incoming, functions, modules,
        EvaluationFlow::kPhased, demands, initializers, closure_writes, definitions, receiver_guards, entry_demands,
        self_order, {}, arrays, guarded, for_of, derived, PhasePrefixDomain::kPredicate,
        selection_placement, ExceptionStageDomain::kOriginal, &original_work, nullptr, {}, {}, cell_coverage, receiver_uses,
        exception_regions, &iterator_proof, sendable_environments, class_storage, CatchPhiBindings::kPreserve,
        &original_retry, {}, {}, lexical_receiver_checks, &prepared_cells, nullptr, &settled_syntax, &checked_input);
    auto* plan = std::get_if<EvaluationPlan>(&original);
    if (!plan) {
      const auto& error = std::get<EvaluationFailure>(original);
      if (!original_retry.expand_selection_domain && (error != Error::kUnsupportedOperation ||
          error.evaluation.input_check != EvaluationInputCheck::kLiteralStagedStorage ||
          error.evaluation.obligation != EvaluationObligation::kProjection)) return original;
      if (original_work > remaining.work) return Error::kWorkLimit;
      remaining.work -= original_work;
    } else {
      if (plan->work > remaining.work) return Error::kWorkLimit;
      remaining.work -= plan->work;
      if (graph.ops.size() > remaining.work) return Error::kWorkLimit;
      if (member_references_inline(*plan, remaining.work)) {
        plan->work = budget.work - remaining.work;
        return original;
      }
    }
    // Keep completed schedules byte-stable. The full original pipeline (also
    // checked reads, literals and member updates) has first refusal. Release
    // its arenas before retrying once from immutable inputs; charge all known
    // work and never reuse a failed attempt's unreported work allowance.
  }
  const auto build_selected = [&](analysis::SemanticBudget grant, ExceptionStageDomain stages,
      std::span<const std::optional<analysis::ValueId>> snapshots, std::uint64_t* spent,
      bool* exact = nullptr, CatchPhiBindings catch_bindings = CatchPhiBindings::kPreserve,
      LiteralProjectionRetry* literal_retry = nullptr, std::span<const analysis::OpId> repeats = {},
      std::optional<analysis::OpId> retain_indexed_selections = {},
      const EvaluationSyntaxChoices* preferred_syntax = nullptr) {
    auto placement = selection_placement;
    placement.retain_indexed_selections = retain_indexed_selections;
    return BuildEvaluation(graph, declarations, object_definitions, grant, incoming, functions,
        modules, EvaluationFlow::kPhased, demands, initializers, closure_writes, definitions, receiver_guards,
        entry_demands, self_order, {}, arrays, guarded, for_of, derived, PhasePrefixDomain::kSelection, placement,
        stages, spent, exact, {}, snapshots, cell_coverage, receiver_uses, exception_regions,
        &iterator_proof, sendable_environments, class_storage, catch_bindings, literal_retry, {}, repeats,
        lexical_receiver_checks, &prepared_cells, preferred_syntax, nullptr, &checked_input);
  };
  if (settled_syntax) {
    // The narrower prefix plan already established a valid spelling without
    // these optional fusions. Start from those choices. If the expanded
    // schedule needs any of the omitted syntax, keep the full search below.
    auto grant = remaining;
    grant.work /= 2;
    std::uint64_t spent = 0;
    auto selected = build_selected(grant, ExceptionStageDomain::kOriginal, {}, &spent, nullptr,
        CatchPhiBindings::kPreserve, nullptr, {}, {}, &*settled_syntax);
    if (spent > remaining.work) return Error::kWorkLimit;
    remaining.work -= spent;
    if (auto* plan = std::get_if<EvaluationPlan>(&selected);
        plan && graph.ops.size() <= remaining.work && member_references_inline(*plan, remaining.work)) {
      plan->work = budget.work - remaining.work;
      return selected;
    }
  }
  const auto represented = [&](const EvaluationPlan& checked, analysis::OpId call, analysis::OpId property) {
    return PhasedMemberReferencePlaced(graph, checked, call, property);
  };
  struct Reference { analysis::OpId call, property; };
  const auto first_missing = [&](EvaluationPlan& checked, std::size_t begin = 0)
      -> std::variant<Reference, std::monostate, Error> {
    for (std::size_t i = begin; i < graph.ops.size(); ++i) {
      if (checked.work >= budget.work) return Error::kWorkLimit;
      ++checked.work;
      const analysis::OpId call{static_cast<std::uint32_t>(i)};
      if (!NeedsMemberReference(graph, checked, call)) continue;
      if (const auto property = MemberProperty(graph, checked, call);
          property && !represented(checked, call, *property)) return Reference{call, *property};
    }
    return std::monostate{};
  };

  // Only a still-unplaced member can try new argument read placements.
  // Spelling a repeated immediate or sharing a private phi snapshot changes
  // the visible-use census. Replay placement on the same ValueProgram with
  // the checked availability, cells and iteration proofs already in scope.
  const auto retry_arguments = [&](std::variant<EvaluationPlan, EvaluationFailure> selected)
      -> std::variant<EvaluationPlan, EvaluationFailure> {
    auto* prior = std::get_if<EvaluationPlan>(&selected);
    if (!prior || receiver_uses != ReceiverUses::kMemberReference ||
        prior->phase_selection_placement == PhaseSelectionPlacement::kStatements ||
        prior->allocated_bytes >= budget.bytes) return selected;
    const auto unresolved = first_missing(*prior);
    if (const auto* error = std::get_if<Error>(&unresolved)) return *error;
    const auto* missing = std::get_if<Reference>(&unresolved);
    if (!missing) return selected;
    const auto* invoke = std::get_if<analysis::ValueInvoke>(&graph.ops[missing->call.value].operation);
    if (!invoke || !invoke->arguments) return selected;
    TreeCheckBudget trial({budget.bytes - prior->allocated_bytes, budget.work - prior->work});
    std::vector<analysis::OpId> repeats;
    try {
      repeats = ProposeRepeatedArgumentImmediates(graph, *prior, missing->call, trial);
    } catch (TreeStructureError error) {
      if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
      prior->work += trial.Work();
      return selected;
    }
    prior->work += trial.Work();
    // Changed argument placements can expose a selection inside a saved
    // result. Finish that schedule on the rebuilt plan before judging the
    // enclosing Reference. Keep already placed calls byte-stable.
    const auto finish_argument = [&](std::variant<EvaluationPlan, EvaluationFailure>& replacement,
        analysis::SemanticBudget allowance, std::uint64_t& spent) -> EvaluationPlan* {
      auto* candidate = std::get_if<EvaluationPlan>(&replacement);
      if (!candidate || MemberProperty(graph, *candidate, missing->call) != missing->property) return nullptr;
      if (represented(*candidate, missing->call, missing->property)) return candidate;
      replacement = FinishResultSavedEvaluation(graph, std::move(*candidate), allowance, for_of, exception_regions);
      candidate = std::get_if<EvaluationPlan>(&replacement);
      spent = candidate ? candidate->work : allowance.work;
      if (!candidate || MemberProperty(graph, *candidate, missing->call) != missing->property ||
          !represented(*candidate, missing->call, missing->property)) return nullptr;
      return candidate;
    };
    if (!repeats.empty()) {
      auto allowance = trial.Remaining();
      allowance.work /= 2;
      std::uint64_t spent = 0;
      auto replacement = build_selected(allowance, prior->exception_stage_domain, {}, &spent, nullptr,
          CatchPhiBindings::kPreserve, nullptr, repeats);
      if (auto* proved = finish_argument(replacement, allowance, spent)) {
        proved->work = prior->work + 2 * proved->work;
        return replacement;
      }
      prior->work += 2 * std::min(spent, allowance.work);
    }

    const auto* order = analysis::PhasedAvailabilityScope::Dominators(graph);
    if (!order) return selected;
    const auto left = trial.Remaining().bytes;
    const auto discovery = (budget.work - prior->work) / 2;
    auto proposal = ProposeSelectionSnapshotAliases(graph, *prior, *order, {left, discovery});
    const auto* snapshots = std::get_if<SelectionSnapshotAliases>(&proposal);
    if (!snapshots) {
      prior->work += discovery;
      return selected;
    }
    prior->work += snapshots->work;
    if (snapshots->values.empty()) return selected;
    const auto retained = snapshots->values.capacity() * sizeof(snapshots->values.front());
    const analysis::SemanticBudget allowance{left - retained, (budget.work - prior->work) / 2};
    std::uint64_t spent = 0;
    auto replacement = build_selected(allowance, prior->exception_stage_domain, snapshots->values, &spent,
        nullptr, CatchPhiBindings::kPreserve, nullptr, repeats);
    if (auto* proved = finish_argument(replacement, allowance, spent)) {
      proved->work = prior->work + 2 * proved->work;
      if (std::holds_alternative<std::monostate>(first_missing(*proved))) return replacement;
      prior->work = proved->work;
      return selected;
    }
    prior->work += 2 * std::min(spent, allowance.work);
    return selected;
  };
  std::uint64_t expanded_work = 0;
  LiteralProjectionRetry literal_retry;
  auto expanded = build_selected(remaining, ExceptionStageDomain::kOriginal, {}, &expanded_work,
      nullptr, CatchPhiBindings::kPreserve, &literal_retry);
  auto* prior = std::get_if<EvaluationPlan>(&expanded);
  if (!prior) {
    if (!literal_retry.uniform_catch && !literal_retry.retain_indexed_selections &&
        !literal_retry.native_after_retention) return expanded;
    if (expanded_work > remaining.work) return Error::kWorkLimit;
    remaining.work -= expanded_work;
    // Retain the established uniform-catch route. A failed private array
    // can also keep its early branch values at their original phi bindings,
    // so only the private writes move to the verified final commit.
    const auto replan = [&](ExceptionStageDomain stages,
                            std::optional<analysis::OpId> retain_indexed_selections,
                            LiteralProjectionRetry* proposal = nullptr)
        -> std::optional<std::variant<EvaluationPlan, EvaluationFailure>> {
      std::uint64_t spent = 0;
      auto retry = build_selected(remaining, stages, {}, &spent, nullptr,
          CatchPhiBindings::kPreserve, proposal, {}, retain_indexed_selections);
      if (auto* plan = std::get_if<EvaluationPlan>(&retry)) {
        plan->work += budget.work - remaining.work;
        return FinishResultSavedEvaluation(graph, std::move(*plan), budget, for_of, exception_regions);
      }
      const auto& failure = std::get<EvaluationFailure>(retry);
      if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return retry;
      if (spent > remaining.work) return EvaluationFailure{Error::kWorkLimit};
      remaining.work -= spent;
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
    return expanded;
  }
  if (prior->work > remaining.work) return Error::kWorkLimit;
  remaining.work -= prior->work;
  bool unmet = false, has_staging = false;
  if (prior->exceptions) for (const auto& slot : prior->exceptions->staging) {
    if (!remaining.work) return Error::kWorkLimit;
    --remaining.work; has_staging |= slot.has_value();
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!remaining.work) return Error::kWorkLimit;
    --remaining.work;
    const analysis::OpId call{static_cast<std::uint32_t>(i)};
    if (!NeedsMemberReference(graph, *prior, call)) continue;
    if (const auto property = MemberProperty(graph, *prior, call))
      unmet |= !MemberReferenceInline(graph, *prior, call, *property);
  }
  if (!unmet || !has_staging) {
    prior->work = budget.work - remaining.work;
    if (!unmet) return expanded;
    return retry_arguments(FinishResultSavedEvaluation(graph, std::move(*prior), budget, for_of, exception_regions));
  }
  // Keep the located legacy refusal if a uniform snapshot cannot close. Both
  // live arenas are admitted. Known failed-proof work is charged exactly;
  // failures without a complete work report consume their full reserved quota.
  if (prior->allocated_bytes > remaining.bytes) return Error::kResourceLimit;
  // Keep a disjoint downstream allowance even when a failed subpass cannot
  // report its partial work. Double successful/precise cost makes plan.work
  // sufficient to rebuild this same bounded trial with the reported grant.
  const auto allowance = remaining.work / 2;
  std::uint64_t stage_work = 0;
  bool exact_stage_cost = false;
  auto staged = build_selected({remaining.bytes - prior->allocated_bytes, allowance}, ExceptionStageDomain::kUniform, {},
      &stage_work, &exact_stage_cost);
  if (auto* plan = std::get_if<EvaluationPlan>(&staged)) {
    plan->work = budget.work - remaining.work + plan->work * 2;
    *prior = EvaluationPlan{};  // Release the previous arena.
  } else {
    const auto& failure = std::get<EvaluationFailure>(staged);
    if (failure == Error::kResourceLimit || failure == Error::kWorkLimit) return staged;
    prior->work = budget.work - remaining.work + stage_work * (exact_stage_cost ? 2 : 1);
    staged = std::move(expanded);
  }
  auto current = FinishResultSavedEvaluation(graph, std::move(std::get<EvaluationPlan>(staged)),
      budget, for_of, exception_regions);
  auto* existing = std::get_if<EvaluationPlan>(&current);
  if (!existing) return current;

  const auto extend_copy_arms = [&](EvaluationPlan& plan, Reference missing, analysis::SemanticBudget left,
                                    RetainedArmStage stage = RetainedArmStage::kAny) {
    // Extend only an unresolved Reference. Keep the current phi schedules
    // and checked placements; a second full evaluation attempt is unnecessary.
    left.work /= 2;
    TreeCheckBudget attempt(left);
    auto result = RetainedArmTrial::kRefused;
    try {
      result = TryRetainedCopyArms(graph, plan, attempt, missing.call, for_of, exception_regions, stage);
    } catch (const EvaluationFailure&) {
      attempt.Step(attempt.Remaining().work);
    } catch (Error) {
      attempt.Step(attempt.Remaining().work);
    } catch (TreeStructureError) {
      attempt.Step(attempt.Remaining().work);
    }
    plan.work += attempt.Work() * 2;
    return result;
  };
  const auto unresolved = first_missing(*existing);
  if (const auto* error = std::get_if<Error>(&unresolved)) return *error;
  const auto* missing = std::get_if<Reference>(&unresolved);
  if (!missing) return current;
  // Equal catch values can have different SSA names at the original Before
  // ports. Prove the dominating saved value on the retained plan, including
  // when the attempt to combine the raw snapshots could not produce a plan.
  analysis::SemanticBudget left{budget.bytes - existing->allocated_bytes, budget.work - existing->work};
  auto proposal = BuildCatchSnapshotAliases(graph, *existing, left);
  if (const auto* error = std::get_if<EvaluationFailure>(&proposal)) return *error;
  auto& aliases = std::get<CatchSnapshotAliases>(proposal);
  existing->work += aliases.work;
  left.work -= aliases.work;
  const auto live = aliases.values.capacity() * sizeof(decltype(aliases.values)::value_type);
  if (live > left.bytes) {
    if (aliases.values.empty()) return current;
    return Error::kResourceLimit;
  }
  left.bytes -= live;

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
    if (prior->allocated_bytes > budget.bytes || live > budget.bytes - prior->allocated_bytes)
      return selected;
    const analysis::SemanticBudget allowance{
        budget.bytes - prior->allocated_bytes - live, (budget.work - prior->work) / 2};
    std::uint64_t spent = 0;
    auto replacement = build_selected(allowance, ExceptionStageDomain::kUniform, {}, &spent, nullptr,
        CatchPhiBindings::kEquivalent);
    if (auto* proved = std::get_if<EvaluationPlan>(&replacement);
        proved && MemberProperty(graph, *proved, missing->call) == missing->property &&
        represented(*proved, missing->call, missing->property)) {
      proved->work = prior->work + 2 * proved->work;
      return replacement;
    }
    prior->work += 2 * std::min(spent, allowance.work);
    return selected;
  };

  const auto finish_with_catch_bindings = [&](EvaluationPlan& prior, Reference earlier, Reference pending,
                                             CatchPhiBindings bindings) -> std::optional<EvaluationPlan> {
    if (prior.allocated_bytes > budget.bytes || live > budget.bytes - prior.allocated_bytes ||
        prior.work >= budget.work)
      return {};
    const analysis::SemanticBudget allowance{
        budget.bytes - prior.allocated_bytes - live, (budget.work - prior.work) / 2};
    std::uint64_t spent = 0;
    auto replacement = build_selected(allowance, ExceptionStageDomain::kUniform, aliases.values, &spent, nullptr,
        bindings);
    const auto places = [&](const EvaluationPlan& plan, Reference reference) {
      return MemberProperty(graph, plan, reference.call) == reference.property &&
          represented(plan, reference.call, reference.property);
    };
    if (auto* proved = std::get_if<EvaluationPlan>(&replacement);
        proved && places(*proved, earlier) && places(*proved, pending)) {
      const auto before = proved->work;
      proved->work += prior.work + before;
      if (std::holds_alternative<std::monostate>(first_missing(*proved))) return std::move(*proved);
      prior.work = proved->work;
    } else {
      prior.work += 2 * std::min(spent, allowance.work);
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
    std::uint64_t spent = 0;
    bool exact = false;
    auto alternative = build_selected(left, ExceptionStageDomain::kUniform, aliases.values, &spent, &exact, catch_bindings);
    auto* alternate = std::get_if<EvaluationPlan>(&alternative);
    const bool same_reference = alternate && MemberProperty(graph, *alternate, missing->call) == missing->property;
    bool resolved = same_reference && represented(*alternate, missing->call, missing->property);
    if (same_reference && !resolved && !aliases.values.empty() &&
        alternate->allocated_bytes <= left.bytes && alternate->work <= left.work) {
      // A single Reference can need both the dominating copies and its
      // retained arm. Finish that proof while this checked plan is live.
      const auto before = alternate->work;
      const auto trial = extend_copy_arms(*alternate, *missing,
          {left.bytes - alternate->allocated_bytes, left.work - before}, RetainedArmStage::kIndependent);
      spent += alternate->work - before;
      if (trial == RetainedArmTrial::kDeferred) {
        if (!deferred_arms) {
          deferred_arms = catch_bindings;
          const auto begin = static_cast<std::size_t>(missing->call.value) + 1;
          if (receiver_uses == ReceiverUses::kMemberReference && spent <= left.work &&
              graph.ops.size() - begin <= left.work - spent) {
            const auto before_search = existing->work;
            const auto next = first_missing(*existing, begin);
            left.work -= existing->work - before_search;
            if (const auto* reference = std::get_if<Reference>(&next)) next_missing = *reference;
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
      alternate->work += existing->work;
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
        const auto retained = compare_bindings ? live : 0;
        auto next = first_missing(*alternate);
        if (const auto* pending = std::get_if<Reference>(&next); pending && repair_arms) {
          const auto trial = extend_copy_arms(*alternate, *pending,
              {budget.bytes - alternate->allocated_bytes - retained, budget.work - alternate->work});
          if (compare_bindings && trial == RetainedArmTrial::kPublished) next = first_missing(*alternate);
        }
        // A later Reference can need a forwarded ordinary phi even when
        // the first Reference already has compatible catch bindings.
        // Keep the established plan unless a checked alternative places both
        // References and leaves no unresolved Reference in the method.
        if (const auto* pending = std::get_if<Reference>(&next); compare_bindings && pending) {
          if (can_reuse_catch)
            if (auto complete = finish_with_catch_bindings(*alternate, *missing, *pending, CatchPhiBindings::kReuse))
              return std::move(*complete);
          if (can_reuse_equivalent)
            if (auto complete = finish_with_catch_bindings(*alternate, *missing, *pending, CatchPhiBindings::kEquivalent))
              return std::move(*complete);
        }
      }
      return alternative;
    }
    if (const auto* error = std::get_if<EvaluationFailure>(&alternative);
        error && (*error == Error::kWorkLimit || *error == Error::kResourceLimit)) return *error;
    if (spent > left.work) return Error::kWorkLimit;
    existing->work += spent;
    left.work -= spent;
    if (!exact) break;
  }
  extend_copy_arms(*existing, *missing, left);
  const auto still_missing = [&](const EvaluationPlan& plan, Reference reference) {
    return NeedsMemberReference(graph, plan, reference.call) &&
        MemberProperty(graph, plan, reference.call) == reference.property &&
        !represented(plan, reference.call, reference.property);
  };
  if (!deferred_arms || receiver_uses != ReceiverUses::kMemberReference)
    return retry_equal_phis(retry_arguments(std::move(current)));

  // Prefer the established schedule. If it places the first Reference but
  // still cannot place the next one, replay the alternative that proved the
  // next Reference and admitted an arm for the first. Neither fact by itself
  // suffices to replace the ordinary schedule.
  const bool combined = !still_missing(*existing, *missing);
  auto retry_mode = deferred_arms;
  if (combined) {
    current = retry_equal_phis(retry_arguments(std::move(current)));
    existing = std::get_if<EvaluationPlan>(&current);
    if (!existing || !composed_arms || !next_missing || !still_missing(*existing, *next_missing)) return current;
    retry_mode = composed_arms;
  }
  if (existing->allocated_bytes > budget.bytes || live > budget.bytes - existing->allocated_bytes)
    return current;
  const analysis::SemanticBudget retry_budget{
      budget.bytes - existing->allocated_bytes - live, budget.work - existing->work};
  std::uint64_t retry_work = 0;
  // The earlier arena was released so the existing routes retained their
  // memory allowance. Rebuild only this alias placement on the same graph.
  auto retry = build_selected({retry_budget.bytes, retry_budget.work / 2}, ExceptionStageDomain::kUniform,
      aliases.values, &retry_work, nullptr, *retry_mode);
  if (auto* alternate = std::get_if<EvaluationPlan>(&retry);
      alternate && MemberProperty(graph, *alternate, missing->call) == missing->property &&
      alternate->allocated_bytes <= retry_budget.bytes && alternate->work <= retry_budget.work) {
    if (!represented(*alternate, missing->call, missing->property)) {
      const auto before = alternate->work;
      extend_copy_arms(*alternate, *missing,
          {retry_budget.bytes - alternate->allocated_bytes, retry_budget.work - before});
      retry_work += alternate->work - before;
    }
    if (represented(*alternate, missing->call, missing->property)) {
      alternate->work += existing->work;
      if (!combined || std::holds_alternative<std::monostate>(first_missing(*alternate))) return retry;
      retry_work = alternate->work - existing->work;
    }
  }
  existing->work += retry_work;
  return combined ? std::move(current) : retry_equal_phis(std::move(current));
}
}  // namespace abcd::source
