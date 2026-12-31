// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_installation.h"
#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "object_descriptor_file.h"
#include "assignment_values.h"
#include "for_in_emission.h"
#include "integer_nan.h"
#include "operand_literal.h"
#include "staged_literal_names.h"
#include "expression_forest.h"
#include "evaluation_sequence.h"
#include "evaluation_liveness.h"
#include "receiver_cell.h"
#include "recovery_scratch.h"
#include "for_of_emission.h"
#include "for_of_evaluation.h"
#include "expression_copies.h"
#include "result_stage_expressions.h"
#include "class_tree.h"
#include "logical_evaluation.h"
#include "literal_field_forest.h"
#include "carried_slot.h"
#include "class_key_operands.h"
#include "direct_class_key.h"
#include "phased_derived_projection.h"

#include <array>
#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>

namespace abcd::source {
namespace {
using Error = ExpressionError;
// Largest fixed non-call shape: base, computed key, stored value.
constexpr std::size_t kFixedExpressionOperands = 3;
void Require(bool condition, Error error) { if (!condition) throw error; }
YieldForm TreeYieldForm(analysis::YieldForm form) {
  switch (form) {
    case analysis::YieldForm::kDirect: return YieldForm::kDirect;
    case analysis::YieldForm::kDelegate: return YieldForm::kDelegate;
  }
  throw Error::kUnsupportedOperation;
}

class ForestBuilder {
 public:
  ForestBuilder(const analysis::ValueProgram& graph,
                const EvaluationPlan& evaluation, FunctionOwnerId owner,
                ExpressionConstants constants,
                BindingPlan bindings, std::span<const ModuleSymbol> modules, RecoveryMode recovery,
                std::span<const std::u16string> names, std::span<const SelectionRegion> logicals, std::span<const BranchPolarity> polarity,
                CallableKind callable, analysis::ArithmeticSemantics arithmetic, const ForInEmissionView* enumeration, const ForOfEmissionView* iteration_view, const ForOfEvaluationInput* iteration_input, const ExceptionResultStages* stages,
                analysis::WorkBlockId entry, std::vector<ExprId>* assignments)
      : iteration_input_(iteration_input), iteration_view_(iteration_view), enumeration_(enumeration), graph_(graph), evaluation_(evaluation), owner_(owner), constants_(constants), modules_(modules), recovery_(recovery), names_(names), logicals_(logicals), polarity_(polarity), callable_(callable), arithmetic_(arithmetic) {
    Require(!evaluation.result_saved || stages, Error::kOwnership);
    result_stages_ = stages; result_entry_ = entry; result_assignments_ = assignments;
    Require(polarity.empty() || polarity.size() == graph.ops.size(), Error::kOwnership);
    forest_.bindings = std::move(bindings);
  }

  ExpressionForest Build() {
    if (!evaluation_.class_projection.key_evaluations.empty()) {
      class_keys_.emplace(graph_, evaluation_, ClassKeyDiagnostics::kRetain);
    }
    PrepareObjectDescriptors();
    std::pmr::vector<std::uint8_t> predicates{&scratch_};
    std::pmr::vector<std::uint8_t> selected_edges{&scratch_};
    std::pmr::vector<std::optional<std::size_t>> logical_joins{&scratch_};
    if (!logicals_.empty()) {
      Reserve(selection_indices_, graph_.ops.size()); selection_indices_.resize(graph_.ops.size());
      Reserve(selection_tasks_, logicals_.size());
      Reserve(selection_built_, logicals_.size()); selection_built_.resize(logicals_.size());
      Reserve(logical_joins, graph_.ops.size()); logical_joins.resize(graph_.ops.size());
      Reserve(predicates, graph_.ops.size()); predicates.resize(graph_.ops.size());
      Reserve(selected_edges, graph_.edges.size()); selected_edges.resize(graph_.edges.size());
      for (const auto& region : logicals_) {
        Require(region.boolean.value < graph_.ops.size() && region.branch.value < graph_.ops.size() &&
            region.boolean != region.branch && region.left.value < graph_.values.size() &&
            region.merged.value < graph_.values.size() &&
            (region.operation == TreeLogical::kAnd || region.operation == TreeLogical::kOr), Error::kOwnership);
        const auto* right = std::get_if<analysis::ValueId>(&region.right);
        const auto* child = std::get_if<SelectionChild>(&region.right);
        const auto* snapshot = std::get_if<SelectionSnapshot>(&region.right);
        const auto* assignment = std::get_if<SelectionAssignment>(&region.right);
        Require(((right && right->value < graph_.values.size() &&
            std::holds_alternative<analysis::OpResult>(graph_.values[right->value].origin)) ||
            (child && child->branch.value < graph_.ops.size()) ||
            (snapshot && region.consequent && snapshot->value.value < graph_.values.size()) ||
            (assignment && region.consequent && assignment->input.value < graph_.uses.size() &&
             AssignmentProducer(evaluation_, assignment->input))) &&
            !predicates[region.boolean.value] && !predicates[region.branch.value], Error::kOwnership);
        const auto select_edge = [&](std::optional<analysis::EdgeId> incoming) {
          if (!incoming) return;
          Require(incoming->value < selected_edges.size() && !selected_edges[incoming->value], Error::kOwnership);
          selected_edges[incoming->value] = 1;
        };
        for (const auto incoming : {region.keep_input, region.evaluate_input}) select_edge(incoming);
        if (region.HasSharedInputs()) for (const auto& condition : region.conditions) {
          select_edge(condition.shared_input);
        }
        if (evaluation_.operations[region.branch.value].kind == EvaluationKind::kLogicalValue ||
            LiteralFieldPrefix(evaluation_,region.branch)) {
          const auto join = graph_.blocks[region.join.value].first_op.value;
          Require(join < graph_.ops.size() && !logical_joins[join], Error::kOwnership);
          logical_joins[join] = static_cast<std::size_t>(&region - logicals_.data());
        }
        selection_indices_[region.branch.value] = static_cast<std::size_t>(&region - logicals_.data());
        if (!region.consequent) predicates[region.boolean.value] = 1;
        if (region.conditions.empty()) predicates[region.branch.value] = 1;
        if (region.logical) {
          for (const auto truth : region.logical->truths) { predicates[truth.value] = 1; }
          for (const auto& condition : region.conditions) { predicates[condition.branch.value] = 1; }
          if (region.logical->shared_right) {
            const auto defer = [&](const SelectionOperand& input) {
              if (const auto* value = std::get_if<analysis::ValueId>(&input)) {
                const auto producer = std::get<analysis::OpResult>(graph_.values[value->value].origin).op;
                predicates[producer.value] = 1;
              }
            };
            defer(region.right); if (region.consequent) defer(*region.consequent);
          }
        }
      }
    }
    Require(constants_.operations.size() == graph_.ops.size(), Error::kConstant);
    const auto carried_properties = CarriedStoreCount();
    Require(evaluation_.receiver_guards.size() == constants_.receiver_guards.size() &&
        std::equal(evaluation_.receiver_guards.begin(), evaluation_.receiver_guards.end(), constants_.receiver_guards.begin()), Error::kOwnership);
    auto calls = forest_.bindings.flow == EvaluationFlow::kNormal
        ? BuildCallPlan(graph_, evaluation_, iteration_input_, constants_.host_operations, constants_.destination)
        : BuildPhasedCallPlan(graph_, evaluation_, iteration_input_, constants_.host_operations, constants_.destination);
    auto* call_plan = std::get_if<CallPlan>(&calls);
    if (!call_plan) {
      const auto error = std::get<CallPlanFailure>(calls);
      if (error == CallPlanError::kResourceLimit) throw Error::kResourceLimit;
      if (error == CallPlanError::kWorkLimit) throw Error::kWorkLimit;
      throw ExpressionFailure{Error::kUnsupportedOperation, error};
    }

    forest_.calls = std::move(*call_plan);
    if (result_stages_) {
      result_index_ = IndexExceptionResultStages(graph_, evaluation_, result_entry_, *result_stages_);
      result_references_.resize(graph_.ops.size());
      for (const auto& call : forest_.calls.operations) {
        if (const auto* member = std::get_if<MemberCall>(&call))
          result_references_[member->property.value] = 1;
      }
      result_emitter_.emplace(*result_index_, forest_);

      ReservePostfixValues();
    }
    Require(forest_.bindings.symbols.size() <= std::numeric_limits<std::uint32_t>::max() &&
        modules_.size() <= std::numeric_limits<std::uint32_t>::max() - forest_.bindings.symbols.size(), Error::kResourceLimit);
    Reserve(module_order_, modules_.size());
    for (std::size_t i = 0; i < modules_.size(); ++i) { module_order_.push_back(i); }
    std::sort(module_order_.begin(), module_order_.end(), [&](auto a, auto b) { return modules_[a] < modules_[b]; });
    for (std::size_t i = 1; i < module_order_.size(); ++i) {
      Require(modules_[module_order_[i - 1]] != modules_[module_order_[i]], Error::kBinding);
    }
    constexpr std::size_t kOriginPartsPerOperation = 2;
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    std::size_t buffered_properties = 0, live_operations = 0;
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      live_operations += op.life == analysis::ValueLife::kLive;
      if (op.life == analysis::ValueLife::kLive &&
          analysis::IsValueOperation<analysis::ValueIterResult>(op.operation)) {
        Require(buffered_properties <= kMaxId - IterResultConstant::kProperties, Error::kResourceLimit);
        buffered_properties += IterResultConstant::kProperties;
      }
      const auto* object = std::get_if<analysis::ValueObjectAllocation>(&op.operation);
      const auto* array = std::get_if<analysis::ValueArrayAllocation>(&op.operation);
      if (op.life != analysis::ValueLife::kLive || !((object && object->literal) || (array && array->literal))) continue;
      const auto* constant = std::get_if<AggregateConstant>(&constants_.operations[i]);
      Require(constant && constant->kind == (array ? AggregateKind::kArray : AggregateKind::kObject) &&
          constant->first <= constants_.properties.size() &&
          constant->count <= constants_.properties.size() - constant->first, Error::kConstant);
      Require(constant->count <= kMaxId - buffered_properties, Error::kResourceLimit);
      buffered_properties += constant->count;
    }
    std::size_t indexed_arguments = 0;
    std::pmr::vector<std::uint32_t> array_sizes{&scratch_};
    bool indexed = false;
    for (const auto& call : forest_.calls.operations) {
      const auto* construct = std::get_if<ConstructCall>(&call);
      indexed |= construct && construct->constructor && construct->array &&
          evaluation_.operations[construct->array->value].kind == EvaluationKind::kRoot;
    }
    if (indexed) {
      Reserve(array_sizes, graph_.ops.size()); array_sizes.resize(graph_.ops.size());
      for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
        const auto* array = std::get_if<analysis::ValueArrayAllocation>(&graph_.ops[i].operation);
        if (!array || !array->literal || graph_.ops[i].life != analysis::ValueLife::kLive) continue;
        const auto* constant = std::get_if<AggregateConstant>(&constants_.operations[i]);
        Require(constant && constant->kind == AggregateKind::kArray, Error::kConstant);
        array_sizes[i] = constant->count;
      }
      if (evaluation_.literals) for (const auto& object : evaluation_.literals->objects) {
        if (!analysis::IsValueOperation<analysis::ValueArrayAllocation>(graph_.ops[object.allocation.value].operation)) continue;
        Require(object.count <= kMaxId - array_sizes[object.allocation.value], Error::kResourceLimit);
        array_sizes[object.allocation.value] += object.count;
      }
      for (const auto& call : forest_.calls.operations) {
        const auto* construct = std::get_if<ConstructCall>(&call);
        if (!construct || !construct->constructor || !construct->array ||
            evaluation_.operations[construct->array->value].kind != EvaluationKind::kRoot) continue;
        Require(array_sizes[construct->array->value] <= kMaxId - indexed_arguments, Error::kResourceLimit);
        indexed_arguments += array_sizes[construct->array->value];
      }
    }
    std::size_t captures = 0;
    for (const auto& function : evaluation_.functions) {
      Require(function.captures.size() <= kMaxId - captures, Error::kResourceLimit);
      captures += function.captures.size();
    }
    Reserve(forest_.closure_captures, captures);
    std::size_t copies = 0, normal_copies = 0, staged_copies = 0, staged_bundles = 0;
    const auto bundles = evaluation_.phis ? evaluation_.phis->bundles.size() : 0;
    if (evaluation_.phis) {
      for (std::size_t b = 0; b < bundles; ++b) {
        const auto& bundle = evaluation_.phis->bundles[b];
        const bool staged = evaluation_.exceptions &&
            std::holds_alternative<ThrowCopies>(evaluation_.exceptions->placements[b]);
        const auto count = staged ? bundle.count : bundle.schedule.steps.size();
        Require(count <= kMaxId - copies, Error::kResourceLimit);
        copies += count;
        if (staged) { staged_copies += count; ++staged_bundles; }
        else normal_copies += count;
      }
    }
    const auto projected = iteration_view_ && !iteration_view_->close_stages.before.empty() ?
        iteration_view_->close_stages.assignments.size() : 0;
    Require(projected <= kMaxId - copies, Error::kResourceLimit);
    copies += projected;
    const auto forwarded = enumeration_ ? enumeration_->stages.assignments.size() : 0;
    Require(forwarded <= kMaxId - copies, Error::kResourceLimit);
    copies += forwarded;
    const auto step_copies = std::size_t{iteration_view_ ? iteration_view_->step_stages.assignment_count : 0} +
        (enumeration_ ? enumeration_->step_stages.assignment_count : 0);
    Require(step_copies <= kMaxId - copies, Error::kResourceLimit);
    copies += step_copies; normal_copies += step_copies;
    const auto catch_copies = evaluation_.exceptions ? evaluation_.exceptions->slots.size() : 0;
    const auto commits = evaluation_.exceptions ? evaluation_.exceptions->commits.size() : 0;
    Require(catch_copies <= kMaxId - copies, Error::kResourceLimit);
    if (std::any_of(logicals_.begin(), logicals_.end(), [&](const auto& region) {
          return region.copy_arms;
        })) {
      Reserve(selection_bundles_, graph_.edges.size());
      selection_bundles_.resize(graph_.edges.size());
      for (std::size_t i = 0; i < evaluation_.phis->bundles.size(); ++i) {
        const auto* edge = std::get_if<analysis::EdgeId>(&evaluation_.phis->bundles[i].incoming);
        if (edge) selection_bundles_[edge->value] = i;
      }
    }
    Require(graph_.ops.size() <= kMaxId / kOriginPartsPerOperation &&
        graph_.uses.size() <= kMaxId &&
        indexed_arguments <= kMaxId - graph_.uses.size() &&
        buffered_properties <= kMaxId - graph_.uses.size() - indexed_arguments,
        Error::kResourceLimit);
    Require(graph_.origins.size() <= kMaxId - graph_.ops.size() &&
        bundles <= kMaxId - graph_.origins.size() - graph_.ops.size() &&
        commits <= kMaxId - graph_.origins.size() - graph_.ops.size() - bundles,
        Error::kResourceLimit);
    // Reuse the literal census, excluding dead operations from the hint.
    Reserve(forest_.expressions, live_operations);
    Reserve(arguments_, graph_.uses.size() + indexed_arguments + buffered_properties);
    const auto copy_origins = graph_.origins.size() + graph_.ops.size() + bundles + commits;
    Require(projected + forwarded <= kMaxId - copy_origins, Error::kResourceLimit);
    Reserve(forest_.origins, copy_origins + projected + forwarded);
    Reserve(forest_.edge_assignments, normal_copies);
    Reserve(forest_.edges, bundles - staged_bundles);
    Reserve(forest_.throw_assignments, staged_copies + projected + forwarded);
    Reserve(forest_.throws, staged_bundles + projected + forwarded);
    Reserve(forest_.close_assignments, projected); forest_.close_assignments.resize(projected);
    Reserve(forest_.catch_assignments, catch_copies);
    Reserve(forest_.catches, commits);
    Reserve(origin_parts_, graph_.ops.size() * kOriginPartsPerOperation);
    Reserve(forest_.operations, graph_.ops.size());
    forest_.operations.resize(graph_.ops.size());
    const auto defined_properties = evaluation_.literals ? evaluation_.literals->definitions.size() : 0;
    Require(defined_properties <= kMaxId - buffered_properties &&
        carried_properties <= kMaxId - buffered_properties - defined_properties, Error::kResourceLimit);
    auto literal_properties = defined_properties + buffered_properties + carried_properties;
    if (evaluation_.literals) {
      for (const auto& object : evaluation_.literals->objects) {
        if (!PrivateLiteralSteps(graph_, evaluation_, object)) continue;
        Require(object.count <= kMaxId - literal_properties, Error::kResourceLimit);
        literal_properties += object.count;
      }
    }
    constexpr auto kPropertiesPerMemberDefinition = std::tuple_size_v<decltype(MemberDefinitionSite{}.Methods())>;
    Require(evaluation_.object_definitions.size() <= (kMaxId - literal_properties) / kPropertiesPerMemberDefinition, Error::kResourceLimit);
    Reserve(forest_.properties, literal_properties + kPropertiesPerMemberDefinition * evaluation_.object_definitions.size());
    if (evaluation_.literals) {
      for (const auto& object : evaluation_.literals->objects) {
        if (object.form == LiteralForm::kExpression || ArrayOwnsStagedObject(*evaluation_.literals, object) ||
            (!evaluation_.logical_objects.empty() && evaluation_.logical_objects[object.allocation.value])) {
          if (objects_.empty()) objects_.resize(graph_.ops.size());
          objects_[object.allocation.value] = &object;
        }
      }
    }
    if (evaluation_.literals) Require(CheckStagedLiteralNames(*evaluation_.literals, evaluation_.logical_objects, constants_, names_), Error::kConstant);
    for (const auto& origin : graph_.origins) {
      Require(origin.disposition != analysis::OriginDisposition::kCombined, Error::kOrigin);
      if (analysis::IsElidedOrigin(origin.disposition))
        forest_.origins.emplace_back(ElidedOrigin{origin.site, origin.pc, origin.original});
      else
        forest_.origins.emplace_back(OriginalSite{origin.site, origin.pc, origin.original});
    }
    std::pmr::vector<DeferredNested> deferred{&scratch_};
    [[maybe_unused]] const auto nested_scratch = NestedTrees(deferred);
    auto deferred_at = deferred.begin();
    // Dependency-free expressions may precede their consumers in execution
    // while following them in the storage array. Build the verified owned
    // leaves once from their original constants/origins, without replaying an
    // effect, context read or allocation. Their physical visit is then inert.
    for (std::size_t i = 0; i < evaluation_.closed_expressions.size(); ++i) {
      if (!evaluation_.closed_expressions[i]) continue;
      const auto& op = graph_.ops[i];
      Require(IsClosedPureValue(graph_, {static_cast<std::uint32_t>(i)}) &&
          op.origin.value < graph_.origins.size() &&
          graph_.origins[op.origin.value].disposition == analysis::OriginDisposition::kRetained, Error::kOwnership);
      forest_.operations[i] = Lower({static_cast<std::uint32_t>(i)}, op, {}, {op.origin.value}, constants_.operations[i]);
      Require(forest_.operations[i].has_value(), Error::kUnsupportedOperation);
    }
    const EvaluationSequence sequence(graph_, evaluation_);

    const bool partial = CanRetainPrefix();
    struct Boundary {
      std::size_t operation = 0, expressions = 0, arguments = 0, origins = 0, parts = 0;
    } boundary{0, 0, 0, forest_.origins.size(), 0};
    std::optional<std::size_t> last_consumer;
    // Ordinary inline producers can follow their consumer in the physical
    // arena. Build each proven execution corridor in its original order;
    // this creates syntax once and never replays the original effects.
    for (std::size_t cursor = 0; cursor < graph_.ops.size(); ++cursor) {
      const auto operation = sequence.At(cursor);
      const auto i = operation.value;
      if (!logical_joins.empty() && logical_joins[i]) LogicalTree(logicals_[*logical_joins[i]]);
      while (deferred_at != deferred.end() && deferred_at->after == operation) {
        LowerNested(deferred_at++->operation);
      }
      if (partial && (!last_consumer || *last_consumer < i))
        boundary = {i, forest_.expressions.size(), arguments_.size(),
                    forest_.origins.size(), origin_parts_.size()};
      if (partial && evaluation_.operations[i].kind == EvaluationKind::kInline) {
        const auto consumer = evaluation_.operations[i].consumer;
        Require(consumer && consumer->value < graph_.uses.size(), Error::kOwnership);
        const auto* owner = std::get_if<analysis::OpId>(&graph_.uses[consumer->value].owner);
        Require(owner != nullptr && owner->value > i && owner->value < graph_.ops.size(), Error::kOwnership);
        const auto target = owner->value;
        last_consumer = std::max(last_consumer.value_or(i), static_cast<std::size_t>(target));
      }
      try {
        // Every specialized lowering returns here before the optional normal
        // result enclosure. It must not bypass saving by continuing the loop.
        const auto lower = [&] {
        const auto& op = graph_.ops[i];
        if (evaluation_.operations[i].kind == EvaluationKind::kForOfEvent) {
          const auto member = evaluation_.for_of->operations[i];
          Require(member.has_value(),Error::kOwnership);
          if(member->role == ForOfRole::kAcquisition)
            forest_.operations[i]=Use(op.first_use,{op.origin.value});
          return;
        }
        if (enumeration_ && enumeration_->forwarded_operations[i]) return;
        if (enumeration_ && evaluation_.operations[i].kind == EvaluationKind::kForInEvent) {
          const auto member = *evaluation_.for_in->operations[i];
          if (evaluation_.for_in->loops[member.loop].acquisition == analysis::OpId{static_cast<std::uint32_t>(i)})
            forest_.operations[i] = Use(op.first_use, {op.origin.value});
          return;
        }
        if (!evaluation_.closed_expressions.empty() && evaluation_.closed_expressions[i]) return;
        // A selected edge can need a primitive leaf before its storage-array
        // position. The syntax still executes inside the original arm.
        if (forest_.operations[i] && (evaluation_.operations[i].kind == EvaluationKind::kPhiInput ||
            evaluation_.operations[i].kind == EvaluationKind::kRoot) &&
            IsSelectionConstant(graph_, {static_cast<std::uint32_t>(i)})) return;
        if (op.life != analysis::ValueLife::kLive || (!predicates.empty() && predicates[i])) return;
        Require(op.origin.value < graph_.origins.size() &&
                    graph_.origins[op.origin.value].disposition == analysis::OriginDisposition::kRetained,
                Error::kOrigin);
        const TreeOriginId origin{op.origin.value};
        if (std::binary_search(constants_.receiver_guards.begin(), constants_.receiver_guards.end(),
            analysis::OpId{static_cast<std::uint32_t>(i)})) {
          Require(analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation) && !op.result, Error::kOwnership);
          return;
        }
        if (std::binary_search(constants_.lexical_receiver_checks.begin(),
            constants_.lexical_receiver_checks.end(), operation)) {
          Require(IsArrowCallable(callable_) &&
              analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation), Error::kOwnership);
          forest_.operations[i] = Add(ThisExpr{owner_}, origin);
          return;
        }
        if (constants_.derived_protocol &&
            std::binary_search(constants_.derived_protocol->reads.begin(),
                               constants_.derived_protocol->reads.end(),
                               analysis::OpId{static_cast<std::uint32_t>(i)})) {
          Require(callable_ == CallableKind::kDerivedConstructor &&
                      analysis::IsValueOperation<analysis::ValueSuperCheck>(
                          op.operation),
                  Error::kOwnership);
          forest_.operations[i] = Add(ThisExpr{owner_}, origin);
          return;
        }
        if (IsAbsentHeritageTransport(graph_, evaluation_, op)) return;
        if (evaluation_.operations[i].kind == EvaluationKind::kElidedPure || evaluation_.operations[i].kind == EvaluationKind::kPostfixUpdate || evaluation_.operations[i].kind == EvaluationKind::kCellUpdate ||
            evaluation_.operations[i].kind == EvaluationKind::kAlias)
          return;
        // Staged definitions assemble the expression at their last Commit.
        // A verified native child retains its original operand tree.
        const auto& field_commits = evaluation_.literal_fields.commits;
        if (!field_commits.empty() && field_commits[i]) return;
        if (!field_commits.empty() && evaluation_.operations[i].kind == EvaluationKind::kInitializer &&
            IsLiteralDefinition(op.operation) && DynamicInstallation(graph_, op) == MemberInstallation::kNone) {
          const auto base = ResolveEvaluationOperand(evaluation_, graph_.uses[op.first_use.value].operand);
          const auto* value = std::get_if<analysis::ValueId>(&base);
          const auto* result = value ? std::get_if<analysis::OpResult>(&graph_.values[value->value].origin) : nullptr;
          if (result && field_commits[result->op.value] == operation) {
            const auto* object = ObjectAt(result->op);
            Require(object != nullptr, Error::kOwnership);
            forest_.operations[result->op.value] = Object(*object,
                TreeOriginId{graph_.ops[result->op.value].origin.value});
            return;
          }
        }
        const auto* literal_object = ObjectAt(operation);
        if (!evaluation_.logical_objects.empty() && evaluation_.logical_objects[i] &&
            (!literal_object || literal_object->form == LiteralForm::kStatements)) return;
        if (evaluation_.operations[i].kind == EvaluationKind::kInitializer &&
            IsStagedLiteral(evaluation_.literals ? &*evaluation_.literals : nullptr, {static_cast<std::uint32_t>(i)})) {
          if (ArrayOwnsStagedField(graph_, evaluation_, operation)) return;
          const auto base = std::get<analysis::ValueId>(
              ResolveEvaluationOperand(evaluation_, graph_.uses[op.first_use.value].operand));
          const auto allocation = std::get<analysis::OpResult>(graph_.values[base.value].origin).op;
          const auto* object = ObjectAt(allocation);
          Require(object != nullptr, Error::kOwnership);
          if (evaluation_.logical_objects[allocation.value] != analysis::OpId{static_cast<std::uint32_t>(i)}) return;
          forest_.operations[allocation.value] = Object(*object,
              TreeOriginId{graph_.ops[allocation.value].origin.value});
          return;
        }
        if(MemberUpdateIntrinsic(evaluation_,{static_cast<std::uint32_t>(i)}))return;
        if(const auto* update=MemberUpdateAt(evaluation_,{static_cast<std::uint32_t>(i)})) {
          LowerMutation(*update);
          return;
        }
        if (HasArraySelections(evaluation_)) {
          const auto* arrays = ArrayInitializations(evaluation_);
          if (const auto owner = arrays->owners[i]; owner && !arrays->nested[owner->value]) {
            const auto* array = ArrayLiteralFor(evaluation_, *owner);
            if (array && array->composed && arrays->steps[array->first + array->count - 1].operation == operation)
              LowerNested(*owner);
          }
        }
        if (evaluation_.operations[i].kind == EvaluationKind::kInitializer ||
            evaluation_.operations[i].kind == EvaluationKind::kNestedLiteral) return;
        if (evaluation_.operations[i].kind == EvaluationKind::kConcurrentNotification || evaluation_.operations[i].kind == EvaluationKind::kEnvironment ||
            evaluation_.operations[i].kind == EvaluationKind::kModulePrologue ||
            evaluation_.operations[i].kind == EvaluationKind::kTemplateConstruction || evaluation_.operations[i].kind == EvaluationKind::kMemberProjection ||
            evaluation_.operations[i].kind == EvaluationKind::kArrayCursor) return;
        if(const auto* site=TemplateSite(evaluation_,{static_cast<std::uint32_t>(i)})) {
          forest_.operations[i] = TemplateExpression(*site, origin);
          return;
        }
        if (const auto* array = ArrayLiteralFor(evaluation_, {static_cast<std::uint32_t>(i)})) {
          if (!array->composed) forest_.operations[i] = Array(*array, origin);
          return;
        }
        if (GuardedInput(evaluation_, {static_cast<std::uint32_t>(i)})) {
          CheckedLoad({static_cast<std::uint32_t>(i)}, origin);
          return;
        }
        if (evaluation_.operations[i].kind == EvaluationKind::kGuardedCellRead) return;
        if (evaluation_.operations[i].kind == EvaluationKind::kModuleGuard ||
            evaluation_.operations[i].kind == EvaluationKind::kCellGuard) return;
        if (analysis::IsValueOperation<analysis::ValueModuleRead>(op.operation)) {
          Module(i, op, origin);
          return;
        }
        if (const auto* store = std::get_if<analysis::ValueModuleWrite>(&op.operation)) {
          const auto* binding = std::get_if<ModuleStoreConstant>(&constants_.operations[i]);
          Require(binding && binding->slot == store->slot && op.use_count == 1, Error::kConstant);
          const auto found = std::lower_bound(module_order_.begin(), module_order_.end(), binding->target,
              [&](auto index, auto target) { return modules_[index] < target; });
          Require(found != module_order_.end() && modules_[*found] == binding->target, Error::kBinding);
          const SymbolId symbol{static_cast<std::uint32_t>(forest_.bindings.symbols.size() + *found)};
          const auto value = Use(op.first_use, origin);
          if (binding->initialize) {
            forest_.SetInitialization(operation, symbol);
            forest_.operations[i] = value;
          } else forest_.operations[i] = Add(AssignmentExpr{SymbolTarget{symbol}, value}, origin);
          return;
        }
        if (const auto* load = std::get_if<analysis::SendableLoad>(&op.operation)) {
          forest_.operations[i] = InitializedSendableRead(i, *load, origin);
          return;
        }
        if (const auto* store = std::get_if<analysis::SendableStore>(&op.operation)) {
          const auto* binding = std::get_if<SendableModuleStoreConstant>(&constants_.operations[i]);
          Require(binding && !store->address.depth.value && store->address.slot == binding->slot &&
              op.use_count == 1, Error::kConstant);
          const auto symbol = ModuleReference(binding->target);
          const auto value = Use(op.first_use, origin);
          if (binding->form == SendableModuleStoreConstant::Form::kClassAssignment)
            forest_.operations[i] = Add(AssignmentExpr{SymbolTarget{symbol}, value}, origin);
          else {
            forest_.SetInitialization(operation, symbol);
            forest_.operations[i] = value;
          }
          return;
        }
        if (literal_object) {
          forest_.operations[i] = Object(*literal_object, origin);
          return;
        }
        if (!std::holds_alternative<NoCall>(forest_.calls.operations[i])) {
          forest_.operations[i] = Call(op, forest_.calls.operations[i], origin);
          return;
        }
        if (const auto* call = std::get_if<analysis::ValueSuperCall>(&op.operation)) {
          Require(call->callee == analysis::SuperCalleeSource::kInvocationFunction, Error::kUnsupportedOperation);
          Require(op.use_count == call->arguments + (call->source == analysis::SuperArgumentSource::kInvocationFrame ? 1U : 0U) && op.result, Error::kOwnership);
          if (call->source == analysis::SuperArgumentSource::kInvocationFrame &&
              forest_.bindings.parameter_form == ParameterForm::kInvocationRest) {
            const auto* phased = constants_.phased_derived;
            Require((constants_.derived_constructor ||
                (phased && phased->Form() == DerivedConstructorForm::kInvocationRest)) && constants_.invocation_owner &&
                callable_ == CallableKind::kDerivedConstructor && !forest_.bindings.symbols.empty() &&
                std::holds_alternative<InvocationRestBinding>(forest_.bindings.symbols.front()), Error::kBinding);
            // This leaf is owned by the super event. It is a source invocation
            // binding, not a fabricated ValueRestArguments instruction or use.
            const auto rest = Add(SymbolExpr{SymbolId{0}}, origin);
            forest_.operations[i] = Add(SuperCallExpr{SpreadArguments{rest}, call->source}, origin);
            return;
          }
          const ArgumentRange arguments{static_cast<std::uint32_t>(arguments_.size()), call->arguments};
          for (std::uint32_t j = 0; j < call->arguments; ++j) {
            Require(arguments_.size() < arguments_.capacity(), Error::kResourceLimit);
            arguments_.push_back(Use(analysis::UseId{op.first_use.value + j}, origin));
          }
          forest_.operations[i] = Add(SuperCallExpr{arguments, call->source}, origin);
          return;
        }
        if(analysis::IsValueOperation<analysis::ValueObjectRest>(op.operation)) {
          forest_.operations[i]=Rest(op,origin);return;
        }
        if (analysis::IsValueOperation<analysis::ValueArgumentSnapshot>(op.operation)) {
          const ArgumentRange slots{static_cast<std::uint32_t>(arguments_.size()), op.use_count};
          for (std::uint32_t j = 0; j < op.use_count; ++j) {
            Require(arguments_.size() < arguments_.capacity(), Error::kResourceLimit);
            arguments_.push_back(Operand(graph_.uses[op.first_use.value + j].operand, origin));
          }
          forest_.operations[i] = Add(ArgumentSnapshotExpr{owner_, slots}, origin);
          return;
        }
        if (analysis::IsValueOperation<analysis::ValueClassCreation>(op.operation)) {
          Class(i, op, origin); return;
        }
        if (analysis::IsValueOperation<analysis::ValueSuperSpread>(op.operation)) {
          // Native parent/iterator semantics are source premises; receiver,
          // argument and callable ownership still require proof.
          Require(callable_ == CallableKind::kDerivedConstructor && op.result && op.use_count == 2,
              Error::kOwnership);
          const auto iterable = Use(analysis::UseId{op.first_use.value + 1}, origin);
          forest_.operations[i] = Add(SuperCallExpr{SpreadArguments{iterable}}, origin);
          return;
        }
        if (const auto cell = AbsorbedCellPostfix(graph_, evaluation_, {static_cast<std::uint32_t>(i)})) {
          forest_.operations[i] = LowerCellPostfix(*cell, origin);
          return;
        }
        const auto install = DynamicInstallation(graph_, op);
        if (install != MemberInstallation::kNone) {
          Require(evaluation_.call_spread_contract == SourceContract::kLanguageSourceV10, Error::kUnsupportedOperation);
          const auto base = Use(op.first_use, origin);
          MemberKey key;
          unsigned ordinal = 1;
          if (install == MemberInstallation::kMethod) {
            const auto* name = std::get_if<NameId>(&constants_.operations[i]);
            Require(name && name->value < constants_.name_count, Error::kConstant);
            key = *name;
          } else {
            key = ComputedKey{Use({op.first_use.value + 1}, origin)};
            ordinal = install == MemberInstallation::kSetter ? 3 : 2;
          }
          const auto value = Use({op.first_use.value + ordinal}, origin);
          Require(std::holds_alternative<FunctionExpr>(forest_.expressions[value.value].expression), Error::kOwnership);
          forest_.operations[i] = Add(AssignmentExpr{MemberTarget{base, key}, value,
              analysis::PropertyLookup::kObject, install}, origin);
          return;
        }
        if (const auto* method = std::get_if<analysis::ValueFunctionCreation>(&op.operation);
            method && method->home_object == analysis::HomeObjectInput::kAccumulator) {
          Require(evaluation_.call_spread_contract == SourceContract::kLanguageSourceV10 &&
              IsInstalledMethod(graph_, op), Error::kOwnership);
          forest_.operations[i] = Lower(operation, op, {}, origin, constants_.operations[i]);
          return;
        }
        std::array<ExprId, kFixedExpressionOperands> operands{};
        Require(op.use_count <= operands.size(), Error::kUnsupportedOperation);
        for (std::uint32_t j = 0; j < op.use_count; ++j) {
          operands[j] = Use(analysis::UseId{op.first_use.value + j}, origin);
        }
        forest_.operations[i] =
            Lower({static_cast<std::uint32_t>(i)}, op, operands, origin, constants_.operations[i]);
        };
        lower();
        if (evaluation_.operations[i].kind != EvaluationKind::kPostfixUpdate) StageResult(operation);
        StagePostfixResult(operation);
      } catch (Error error) {
        if (error != Error::kUnsupportedOperation) throw;
        if (!partial) {
          if (class_keys_) {
            const auto& op = graph_.ops[i].operation;
            const auto* unary = std::get_if<analysis::ValueUnary>(&op);
            if ((unary && unary->op == analysis::UnaryOperator::kToPropertyKey) ||
                analysis::IsValueOperation<analysis::ValueDefineAccessor>(op) ||
                analysis::IsValueOperation<analysis::ValueComputedOwnWrite>(op)) {
              if (const auto* placement = class_keys_->Refusal(operation, constants_.destination))
                throw ExpressionFailure{error, ClassKeyPlacementFailure{operation, *placement}};
            }
          }
          throw;
        }
        // Roll back the entire unfinished inline expression, not just its last
        // opcode. Retain only roots whose operands have all been consumed.
        forest_.expressions.resize(boundary.expressions);
        arguments_.resize(boundary.arguments);
        forest_.origins.resize(boundary.origins);
        origin_parts_.resize(boundary.parts);
        for (std::size_t omitted = boundary.operation; omitted < forest_.operations.size(); ++omitted) {
          forest_.operations[omitted].reset();
        }
        forest_.recovery_stop = analysis::OpId{static_cast<std::uint32_t>(boundary.operation)};
        break;
      }
    }
    Require(deferred_at == deferred.end(), Error::kOwnership);
    Require(built_functions_ == evaluation_.functions.size(), Error::kOwnership);
    Require(next_module_ == evaluation_.modules.size(), Error::kOwnership);
    for (const auto& region : logicals_) {
      if (evaluation_.operations[region.branch.value].kind != EvaluationKind::kLogicalValue) LogicalTree(region);
    }
    const auto copied = AppendCopyExpressions(
        graph_, evaluation_, forest_, owner_, callable_, selected_edges,
        result_index_ ? &*result_index_ : nullptr, iteration_view_, enumeration_);
    if (copied) throw copied->kind;
    if(iteration_view_) {
      Reserve(forest_.for_of_exits,iteration_view_->closes.size());forest_.for_of_exits.resize(iteration_view_->closes.size());
      for(std::size_t n=0;n<iteration_view_->closes.size();++n){const auto& close=iteration_view_->closes[n];
        if(!close || !close->payload || close->yield)continue;
        const auto& edge=graph_.edges[close->edge.value];
        if (!HasExplicitForOfPayload(close->pending.kind, edge.kind == analysis::FlowEdgeKind::kException,
            iteration_view_->close_blocks[edge.source.value])) continue;
        // A close edge can leave a Catch phase. Its operation belongs
        // to Before, but both phases share the checked input site.
        const auto site = graph_.phases[edge.source.value].instruction;
        Require(site.value < graph_.input.sites.size(), Error::kOrigin);
        const auto op = graph_.input.sites[site.value];
        Require(op && op->value < graph_.ops.size(), Error::kOrigin);
        const auto origin = graph_.ops[op->value].origin;
        Require(origin.value < graph_.origins.size() && graph_.origins[origin.value].site == site, Error::kOrigin);
        const analysis::ValueOperand payload=std::holds_alternative<ForOfUndefined>(*close->payload)?analysis::ValueOperand{analysis::SpecialValue::kUndefined}:analysis::ValueOperand{std::get<analysis::ValueId>(*close->payload)};
        forest_.for_of_exits[n]=Operand(payload,{origin.value});
      }
    }
    if (result_emitter_) {
      const auto range = result_index_->invocation;
      if (range.count) {
        const TreeOriginId origin{static_cast<std::uint32_t>(forest_.origins.size())};
        Require(GrowSyntax(forest_.origins, 1), Error::kResourceLimit);
        forest_.origins.emplace_back(EntryOrigin{});
        Reserve(forest_.invocation_saves, range.count);
        for (std::size_t i = range.first; i < range.first + range.count; ++i) {
          const auto value = Operand(result_index_->writes[i].value, origin);
          Require(GrowSyntax(forest_.expressions, 1), Error::kResourceLimit);
          const auto saved = result_emitter_->EmitInvocation(i, value, origin);
          forest_.invocation_saves.push_back(saved);

        }
      }
      *result_assignments_ = result_emitter_->Finish();

    }
    // Range IDs refer to append order. Publish only the populated prefix
    // after all retries have finished rolling back provisional entries.
    forest_.arguments.assign(arguments_.begin(), arguments_.end());
    forest_.origin_parts.assign(origin_parts_.begin(), origin_parts_.end());
    return std::move(forest_);
  }

 private:
  void ReservePostfixValues() {
    const auto& index = *result_index_;
    for (std::size_t i = index.invocation.count; i < index.writes.size(); ++i) {
      const auto update = *index.writes[i].producer;
      if (evaluation_.operations[update.value].kind != EvaluationKind::kPostfixUpdate ||
          index.producers[update.value].first != i) continue;
      const auto source = PostfixSource(graph_, evaluation_, update);
      Require(source && PostfixUpdateOf(graph_, evaluation_, *source) == update, Error::kOwnership);
      if (postfix_values_.empty()) {
        Reserve(postfix_values_, graph_.ops.size());
        postfix_values_.resize(graph_.ops.size());
      }
      Require(GrowSyntax(forest_.bindings.symbols, 1), Error::kResourceLimit);
      postfix_values_[source->value] = SymbolId{static_cast<std::uint32_t>(forest_.bindings.symbols.size())};
      forest_.bindings.symbols.emplace_back(PostfixValueBinding{});
    }
  }
  void StagePostfixResult(analysis::OpId source) {
    if (postfix_values_.empty() || !postfix_values_[source.value]) return;
    const auto update = *PostfixUpdateOf(graph_, evaluation_, source);
    Require(forest_.operations[source.value] && forest_.bindings.updates[source.value], Error::kUnavailableValue);
    const auto previous = *postfix_values_[source.value];
    const TreeOriginId source_origin{graph_.ops[source.value].origin.value};
    const TreeOriginId update_origin{graph_.ops[update.value].origin.value};
    // The native postfix action changes its scratch on success and returns
    // the converted old value. Save that old value once, publish the new
    // result from scratch, then return the old value to the original use.
    const auto keep = Add(AssignmentExpr{SymbolTarget{previous}, *forest_.operations[source.value]}, source_origin);
    const auto updated = Add(SymbolExpr{*forest_.bindings.updates[source.value]}, update_origin);
    const auto save = SaveResult(update, updated);
    const auto old = Add(SymbolExpr{previous}, source_origin);
    const auto tail = Add(SequenceExpr{save, old}, source_origin);
    forest_.operations[source.value] = Add(SequenceExpr{keep, tail}, source_origin);
  }
  void StageResult(analysis::OpId operation) {
    if (!result_index_ || !result_index_->producers[operation.value].count) return;
    Require(forest_.operations[operation.value].has_value(), Error::kUnavailableValue);
    forest_.operations[operation.value] = SaveResult(operation, *forest_.operations[operation.value]);
  }
  ExprId SaveResult(analysis::OpId operation, ExprId value) {
    Require(GrowSyntax(forest_.expressions, result_index_->producers[operation.value].count),
        Error::kResourceLimit);
    const auto installed = result_emitter_->Emit(operation,
        value, TreeOriginId{graph_.ops[operation.value].origin.value},
        result_references_[operation.value] ? ResultStageUse::kReference : ResultStageUse::kValue);

    return installed;
  }
  void LogicalTree(const SelectionRegion& root) {
    const auto root_index = static_cast<std::size_t>(&root - logicals_.data());
    if (selection_built_[root_index]) return;
    selection_tasks_.push_back(root_index);
    while (!selection_tasks_.empty()) {
      const auto index = selection_tasks_.back(); const auto& region = logicals_[index];
      std::optional<std::size_t> pending;
      const auto child = [&](const SelectionOperand& input) {
        const auto* nested = std::get_if<SelectionChild>(&input);
        if (!nested) return;
        Require(nested->branch.value < selection_indices_.size() && selection_indices_[nested->branch.value], Error::kOwnership);
        const auto dependency = *selection_indices_[nested->branch.value];
        Require(dependency < index && logicals_[dependency].parent == region.branch, Error::kOwnership);
        if (!selection_built_[dependency]) pending = dependency;
      };
      if (!region.logical || !region.logical->shared_right) {
        child(region.right); if (region.consequent) child(*region.consequent);
      }
      if (pending) { selection_tasks_.push_back(*pending); continue; }
      Logical(region); selection_built_[index] = 1; selection_tasks_.pop_back();
    }
  }
  void Logical(const SelectionRegion& region) {
    const TreeOriginId boolean_origin{graph_.ops[region.boolean.value].origin.value};
    const TreeOriginId branch_origin{graph_.ops[region.branch.value].origin.value};
    ExprId left;
    if (region.logical) left = Use(region.logical->input, branch_origin);
    else if (region.conditions.empty()) {
      // Logical LHS uses the original predicate input; a conditional retains
      // the predicate's result. Preserve the actual occurrence in either form.
      const auto use = graph_.ops[region.consequent ? region.branch.value : region.boolean.value].first_use;
      left = Use(use, boolean_origin);
    }
    const auto* selection = FindPhaseSelectionOperand(graph_, evaluation_, region.branch);
    const auto& condition_prefixes = region.original_prefix ? region.original_condition_prefixes :
        selection ? selection->condition_prefixes : region.original_condition_prefixes;
    std::size_t prefix_end = condition_prefixes.size();
    const auto condition = [&](analysis::OpId branch) {
      Require(forest_.operations[branch.value].has_value(), Error::kOwnership);
      auto result = *forest_.operations[branch.value];
      while (prefix_end && condition_prefixes[prefix_end - 1].branch == branch) {
        const auto id = condition_prefixes[--prefix_end].operation;
        const auto& op = graph_.ops[id.value];
        Require(forest_.operations[id.value].has_value(), Error::kOwnership);
        auto expression = *forest_.operations[id.value];
        if (evaluation_.operations[id.value].temporary) {
          Require(op.result.has_value(), Error::kOwnership);
          const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[op.result->value]);
          Require(symbol != nullptr, Error::kBinding);
          expression = Add(AssignmentExpr{SymbolTarget{*symbol}, expression}, TreeOriginId{op.origin.value});
        }
        result = Add(SequenceExpr{expression, result}, TreeOriginId{graph_.ops[branch.value].origin.value});
      }
      return result;
    };
    if (!region.logical && !region.conditions.empty()) {
      Require(region.consequent && region.conditions.front().branch == region.branch, Error::kOwnership);
      const auto last = region.conditions.back().branch;
      Require(forest_.operations[last.value].has_value(), Error::kOwnership);
      left = condition(last);
      for (auto i = region.conditions.size() - 1; i != 0; --i) {
        const auto branch = region.conditions[i - 1].branch;
        Require(forest_.operations[branch.value].has_value(), Error::kOwnership);
        left = Add(LogicalExpr{TreeLogical::kOr, condition(branch), left},
            TreeOriginId{graph_.ops[branch.value].origin.value});
      }
    }
    Require(prefix_end == 0, Error::kOwnership);
    const auto operand = [&](const SelectionOperand& input) {
      if (const auto* assignment = std::get_if<SelectionAssignment>(&input)) return Use(assignment->input, branch_origin);
      if (const auto* snapshot = std::get_if<SelectionSnapshot>(&input)) return Operand(snapshot->value, branch_origin);
      analysis::OpId producer;
      if (const auto* child = std::get_if<SelectionChild>(&input)) producer = child->branch;
      else {
        const auto value = std::get<analysis::ValueId>(input);
        producer = std::get<analysis::OpResult>(graph_.values[value.value].origin).op;
      }
      Require(producer.value < forest_.operations.size(), Error::kOwnership);
      if (!forest_.operations[producer.value]) {
        Require(evaluation_.operations[producer.value].kind == EvaluationKind::kPhiInput && IsSelectionConstant(graph_, producer), Error::kOwnership);
        const auto& op = graph_.ops[producer.value];
        forest_.operations[producer.value] = Operand(graph_.uses[op.first_use.value].operand, TreeOriginId{op.origin.value});
      }
      return *forest_.operations[producer.value];
    };
    const auto* call = FindPhaseSelectionOperand(graph_, evaluation_, region.branch);
    const auto* prefixes = region.original_prefix ? &*region.original_prefix : call ? &call->prefix : nullptr;
    if (prefixes) {
      for (auto i = prefixes->size(); i != 0;) {
        const auto id = (*prefixes)[--i]; const auto& op = graph_.ops[id.value];
        Require(forest_.operations[id.value].has_value(), Error::kOwnership);
        auto prefix = *forest_.operations[id.value];
        const TreeOriginId origin{op.origin.value};
        if (evaluation_.operations[id.value].temporary) {
          Require(op.result.has_value(), Error::kOwnership);
          const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[op.result->value]);
          Require(symbol != nullptr, Error::kBinding);
          prefix = Add(AssignmentExpr{SymbolTarget{*symbol}, prefix}, origin);
        }
        left = Add(SequenceExpr{prefix, left}, branch_origin);
      }
    }
    const auto copy_arm = [&](std::optional<analysis::EdgeId> edge) {
      Require(edge && selection_bundles_[edge->value], Error::kOwnership);
      const auto range = AppendSelectedEdgeCopies(graph_, evaluation_, forest_, owner_, callable_,
          *selection_bundles_[edge->value], iteration_view_, enumeration_);
      const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[region.merged.value]);
      Require(symbol && range.count, Error::kBinding);
      auto value = Add(SymbolExpr{*symbol}, branch_origin);
      for (std::size_t i = range.count; i != 0; --i) {
        value = Add(SequenceExpr{forest_.edge_assignments[range.first + i - 1], value}, branch_origin);
      }
      return value;
    };
    const auto arm = [&](ExprId result, bool consequent) {
      const auto effects = region.ArmEffects(consequent);
      for (std::size_t i = effects.size(); i != 0;) {
        const auto effect = effects[--i];
        if (region.copy_arms && !forest_.operations[effect.value] &&
            evaluation_.operations[effect.value].kind == EvaluationKind::kRoot && IsSelectionConstant(graph_, effect))
          LowerNested(effect);
        Require(forest_.operations[effect.value].has_value(), Error::kOwnership);
        auto expression = *forest_.operations[effect.value];
        if (evaluation_.operations[effect.value].temporary) {
          const auto& op = graph_.ops[effect.value];
          Require(op.result.has_value(), Error::kOwnership);
          const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[op.result->value]);
          Require(symbol != nullptr, Error::kBinding);
          expression = Add(AssignmentExpr{SymbolTarget{*symbol}, expression}, TreeOriginId{op.origin.value});
        }
        result = Add(SequenceExpr{expression, result}, branch_origin);
      }
      return result;
    };
    Require(region.arm_effects.empty() || (region.consequent && !region.logical), Error::kOwnership);
    const auto right = region.copy_arms && region.evaluate_input ? copy_arm(region.evaluate_input) :
        operand(region.logical && region.logical->shared_right ? *region.logical->shared_right :
            region.logical && !region.logical->keep_consequent ? *region.consequent : region.right);
    const auto expression = region.logical
        ? Add(LogicalExpr{region.logical->operation, left, right}, branch_origin)
        : region.consequent ? Add(ConditionalExpr{left,
              arm(region.copy_arms && region.keep_input ? copy_arm(region.keep_input) : operand(*region.consequent), true),
              arm(right, false)}, branch_origin)
        : Combine(Add(LogicalExpr{region.operation, left, right}, boolean_origin), branch_origin);
    if (region.logical) {
      for (const auto truth : region.logical->truths) {
        Combine(expression, {graph_.ops[truth.value].origin.value}); forest_.operations[truth.value] = expression;
      }
      for (const auto& condition : region.conditions) {
        if (condition.branch != region.branch) Combine(expression, {graph_.ops[condition.branch.value].origin.value});
        forest_.operations[condition.branch.value] = expression;
      }
    }
    if (region.logical && region.logical->shared_right) {
      const auto bind = [&](const SelectionRegion& part) {
        const auto leaf = [&](const SelectionOperand& input) {
          if (const auto* value = std::get_if<analysis::ValueId>(&input)) {
            const auto op = std::get<analysis::OpResult>(graph_.values[value->value].origin).op;
            const auto* representative = std::get_if<analysis::ValueId>(&*region.logical->shared_right);
            if (!representative || *representative != *value)
              Combine(right, {graph_.ops[op.value].origin.value});
            forest_.operations[op.value] = right;
          }
        };
        leaf(part.right); if (part.consequent) leaf(*part.consequent);
        if (part.branch != region.branch) for (const auto& test : part.tests) {
          Combine(expression, {graph_.ops[test.operation.value].origin.value});
          forest_.operations[test.operation.value] = expression;
        }
        forest_.operations[part.branch.value] = expression;
      };
      bind(region);
      for (const auto branch : region.logical->shared_branches) {
        const auto index = *selection_indices_[branch.value];
        bind(logicals_[index]); selection_built_[index] = 1;
      }
    }
    if (!region.consequent) forest_.operations[region.boolean.value] = expression;
    if (region.parent || evaluation_.operations[region.branch.value].kind == EvaluationKind::kLogicalValue) {
      forest_.operations[region.branch.value] = expression;
      return;
    }
    const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[region.merged.value]);
    Require(symbol != nullptr, Error::kBinding);
    forest_.operations[region.branch.value] = Add(AssignmentExpr{SymbolTarget{*symbol}, expression}, branch_origin);
  }
  void Module(std::size_t i, const analysis::ValueOp&, TreeOriginId origin) {
    const auto found_module = std::lower_bound(evaluation_.modules.begin(), evaluation_.modules.end(), i,
        [&](const auto& entry, auto index) { return entry.pair.read.value < index; });
    Require(found_module != evaluation_.modules.end() && found_module->pair.read.value == i, Error::kBinding);
    ++next_module_;
    const auto& module = *found_module;
    const auto read = Add(SymbolExpr{ModuleReference(module.target), module.read.loading,
        module.read.domain, module.pair.approximate}, origin);
    const auto expression = module.pair.guard
        ? Combine(read, {graph_.ops[module.pair.guard->value].origin.value}) : read;
    forest_.operations[i] = expression;
    if (module.pair.guard) forest_.operations[module.pair.guard->value] = expression;
  }
  SymbolId ModuleReference(ModuleSymbol target) {
    const auto found = std::lower_bound(module_order_.begin(), module_order_.end(), target,
                      [&](auto index, auto target) {
                        return modules_[index] < target;
                      });
    Require(found != module_order_.end() && modules_[*found] == target, Error::kBinding);
    // FunctionTree appends module aliases in this supplied order after the
    // shared IR bindings. This is a source SymbolId, never an ABC slot.
    return {static_cast<std::uint32_t>(forest_.bindings.symbols.size() + *found)};
  }
  ExprId InitializedSendableRead(std::size_t i, const analysis::SendableLoad& load, TreeOriginId origin) {
    const auto* binding = std::get_if<SendableModuleReadConstant>(&constants_.operations[i]);
    Require(binding && binding->form == SendableModuleReadConstant::Form::kInitialized &&
        !load.address.depth.value && load.address.slot == binding->slot, Error::kConstant);
    return Add(SymbolExpr{ModuleReference(binding->target), analysis::ModuleLoading::kOrdinary, binding->domain}, origin);
  }
  bool CanRetainPrefix() {
    // Initial partial construction handles one normal straight-line region.
    // Other topologies still use the full builder until their region ownership
    // can be retained. Never linearize a branch, exception, cell or phi region.
    if (recovery_ != RecoveryMode::kAllowPartial || evaluation_.flow != EvaluationFlow::kNormal ||
        graph_.blocks.size() != 1 || !graph_.edges.empty() ||
        graph_.blocks[0].first_op.value != 0 || graph_.blocks[0].op_count != graph_.ops.size() ||
        !evaluation_.functions.empty() || !evaluation_.modules.empty() || !modules_.empty() ||
        (evaluation_.phis && !evaluation_.phis->bundles.empty()) ||
        (evaluation_.cells && !evaluation_.cells->cells.cells.empty()) || evaluation_.exceptions ||
        evaluation_.literals || !forest_.bindings.cells.empty()) return false;
    for (const auto& op : graph_.ops) {
      if (analysis::IsValueOperation<analysis::ValueEnvironmentPush>(op.operation) ||
          analysis::IsValueOperation<analysis::ValueEnvironmentPop>(op.operation) ||
          analysis::IsValueOperation<analysis::ValueObjectAllocation>(op.operation)) return false;
    }
    return true;
  }
  // Native class construction is identical in a literal-owned dependency and
  // an ordinary root; the original creation occurrence and heritage prove it.
  void Class(std::size_t i, const analysis::ValueOp& op, TreeOriginId origin) {
    const auto& creation = std::get<analysis::ValueClassCreation>(op.operation);
    const auto* definition = std::get_if<std::shared_ptr<const ClassTree>>(&constants_.operations[i]);
    if (!definition || !*definition) throw Error::kUnsupportedOperation;
    Require(op.use_count == 1, Error::kOwnership);
    if (evaluation_.flow == EvaluationFlow::kPhased) {
      // The actual Before environment has bound every prepared class root.
      // Parent-scope independence alone cannot authorize a phased occurrence.
      Require((**definition).phase_binding &&
                  (**definition)
                      .phase_binding->Matches(
                          constants_.class_creator,
                          analysis::OpId{static_cast<std::uint32_t>(i)}),
              Error::kOwnership);
    }
    const auto* heritage = std::get_if<analysis::ValueId>(&graph_.uses[op.first_use.value].operand);
    const bool absent = heritage && graph_.values[heritage->value].domain == analysis::ValueKinds::Hole();
    Require((*definition)->callable ==
        (absent ? CallableKind::kBaseConstructor : CallableKind::kDerivedConstructor), Error::kOwnership);
    const auto& site = (*definition)->creation;
    Require(site.creation.constructor == creation.constructor && site.creation.literal == creation.literal &&
        site.creation.length == creation.length && site.creation.cache_slot == creation.cache_slot &&
        site.pc == graph_.origins[op.origin.value].pc,
        Error::kConstant);
    ArgumentRange keys{};
    const analysis::OpId creation_id{static_cast<std::uint32_t>(i)};
    if (class_keys_) {
      const auto inputs = class_keys_->ForClass(creation_id);
      Require(inputs.size() <= arguments_.capacity() - arguments_.size(), Error::kResourceLimit);
      keys = {static_cast<std::uint32_t>(arguments_.size()), static_cast<std::uint32_t>(inputs.size())};
      for (const auto& key : inputs) {
        const auto expression = forest_.operations[key.conversion.value];
        Require(expression.has_value(), Error::kOwnership);
        arguments_.push_back(*expression);
      }
    }
    if (!keys.count) {
      keys.first = static_cast<std::uint32_t>(arguments_.size());
      for (const auto& member : (*definition)->definitions) {
        if (!DirectClassKey(graph_, member.site)) continue;
        Require(arguments_.size() < arguments_.capacity(), Error::kResourceLimit);
        const auto use = std::get<ComputedMemberKey>(member.site.key).use;
        arguments_.push_back(Use(use, origin));
        ++keys.count;
      }
    }
    forest_.operations[i] = Add(ClassExpr{*definition, absent ? std::nullopt :
        std::optional{Operand(graph_.uses[op.first_use.value].operand, origin)}, keys,
        class_keys_ ? class_keys_->Timing(creation_id, constants_.destination) : ClassKeyTiming::kPortable}, origin);
  }
  struct DeferredNested { analysis::OpId after, operation; std::size_t order; };
  std::size_t NestedTrees(std::pmr::vector<DeferredNested>& deferred) {
    if (!evaluation_.literals || (evaluation_.literals->nested.empty() && !ArrayInitializations(evaluation_))) return 0;
    // Each checked nested value has one syntax consumer. Redirect own-write
    // consumers to their allocation, then use Kahn's worklist over these
    // ownership edges. Read/call edges and aggregate/property edges may point
    // in opposite IR directions; two scans cannot order their mixed trees.
    // O(operations + nested edges), bounded storage, no recursive lowering or
    // repeated dependency scans. This schedules construction, not execution.
    std::pmr::vector<std::optional<analysis::OpId>> parents{&scratch_};
    std::pmr::vector<std::size_t> pending{&scratch_};
    std::pmr::vector<analysis::OpId> ready{&scratch_};
    std::pmr::vector<std::optional<analysis::OpId>> after{&scratch_};
    Reserve(parents, graph_.ops.size()); parents.resize(graph_.ops.size());
    Reserve(pending, graph_.ops.size()); pending.resize(graph_.ops.size());

    Reserve(ready, graph_.ops.size());
    if (HasArraySelections(evaluation_)) {
      Reserve(after, graph_.ops.size()); after.resize(graph_.ops.size());
    }
    std::size_t count = 0;
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (evaluation_.operations[i].kind != EvaluationKind::kNestedLiteral) continue;
      ++count;
      const auto use = evaluation_.operations[i].consumer;
      Require(use && use->value < graph_.uses.size(), Error::kOwnership);
      const auto* parent = std::get_if<analysis::OpId>(&graph_.uses[use->value].owner);
      Require(parent && parent->value < graph_.ops.size(), Error::kOwnership);
      auto target = *parent;
      if (evaluation_.operations[target.value].kind == EvaluationKind::kInitializer ||
          IsProjectedComputedObjectMethod(graph_, EvaluationMemberOwners(evaluation_), target.value)) {
        if (const auto* arrays = ArrayInitializations(evaluation_); arrays && arrays->owners[target.value]) {
          target = *arrays->owners[target.value];
        } else {
          const auto& definition = graph_.ops[target.value];
          Require(definition.use_count == (analysis::IsValueOperation<analysis::ValueComputedOwnWrite>(definition.operation) ? 3 : 2), Error::kOwnership);
          const auto operand = ResolveEvaluationOperand(evaluation_, graph_.uses[definition.first_use.value].operand);
          const auto* base = std::get_if<analysis::ValueId>(&operand);
          const auto* allocation = base ? std::get_if<analysis::OpResult>(&graph_.values[base->value].origin) : nullptr;
          Require(allocation && ObjectAt(allocation->op), Error::kOwnership);
          target = allocation->op;
        }
      }
      if (evaluation_.operations[target.value].kind != EvaluationKind::kNestedLiteral) continue;
      parents[i] = target; ++pending[target.value];
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (evaluation_.operations[i].kind == EvaluationKind::kNestedLiteral && !pending[i])
        ready.push_back({static_cast<std::uint32_t>(i)});
    }
    for (std::size_t at = 0; at < ready.size(); ++at) {
      const auto id = ready[at]; const auto i = id.value;
      if (!after.empty()) {
        const auto* arrays = ArrayInitializations(evaluation_);
        if (const auto* array = ArrayLiteralFor(evaluation_, id); array && array->composed) {
          const auto last = arrays->steps[array->first + array->count - 1].operation;
          after[i] = std::max(after[i], std::optional{last});
        }
        const auto selected = [&](analysis::OpId owner) {
          const auto& op = graph_.ops[owner.value];
          for (std::uint32_t j = 0; j < op.use_count; ++j) {
            if (SelectedArrayInput(evaluation_, {op.first_use.value + j}))
              after[i] = std::max(after[i], std::optional{owner});
          }
        };
        selected(id);
        if (const auto* literal = ObjectAt(id)) {
          if (ArrayOwnsStagedObject(*evaluation_.literals, *literal))
            for (const auto field : std::span(evaluation_.literals->definitions).subspan(literal->first, literal->count)) {
              selected(field);
            }
        }
      }
      if (!after.empty() && after[i]) {
        if (deferred.empty()) Reserve(deferred, count);
        deferred.push_back({*after[i], id, at});
      } else LowerNested(id);
      if (parents[i]) {
        const auto parent = *parents[i];
        if (!after.empty()) after[parent.value] = std::max(after[parent.value], after[i]);
        Require(pending[parent.value] != 0, Error::kOwnership);
        if (--pending[parent.value] == 0) ready.push_back(parent);
      }
    }
    Require(ready.size() == count, Error::kOwnership);
    // Construct syntax after its phi joins and nested values are ready. This
    // ordering never changes the original source execution owner or catch.
    std::sort(deferred.begin(), deferred.end(), [&](const auto& left, const auto& right) {
      return std::tie(left.after, left.order) < std::tie(right.after, right.order);
    });
    return 0;
  }
  void LowerMutation(const MemberMutationProof& update) {
    const auto i = update.write.value;
    const TreeOriginId origin{graph_.ops[i].origin.value};
    const TreeOriginId get_origin{graph_.ops[update.read.value].origin.value};
    const auto base=Use(update.base,get_origin);
    MemberKey key;
    if(update.key)key=ComputedKey{Use(*update.key,get_origin)};
    else {const auto* name=std::get_if<NameId>(&constants_.operations[i]);Require(name,Error::kConstant);key=*name;}
    const auto rhs=update.rhs?std::optional{Use(*update.rhs,{graph_.ops[update.calculation.value].origin.value})}:std::nullopt;
    MemberMutationExpr mutation{{base,key},MemberIncrement{}};
    if (const auto* increment=std::get_if<MemberIncrement>(&update.operation)) mutation.operation=*increment;
    else { Require(rhs.has_value(),Error::kOwnership); mutation.operation=MemberCompound{std::get<analysis::BinaryOperator>(update.operation),*rhs}; }
    const auto node=Add(mutation,origin);
    for(const auto& port:update.ports){forest_.operations[port.operation.value]=node;if(port.operation.value!=i)Combine(node,{graph_.ops[port.operation.value].origin.value});}
  }
  ExprId TemplateExpression(const TemplateConstruction& site, TreeOriginId origin) {
    auto quasis = std::make_shared<std::vector<TemplateQuasi>>();
    quasis->reserve(site.quasis.size());
    for (const auto& source : site.quasis) {
      const auto* raw = std::get_if<TextId>(&constants_.operations[source.raw.value]);
      Require(raw, Error::kConstant);
      std::optional<TextId> cooked;
      if (source.cooked) {
        const auto* text = std::get_if<TextId>(&constants_.operations[source.cooked->value]);
        Require(text, Error::kConstant);
        cooked = *text;
      }
      quasis->push_back({*raw, cooked});
    }
    return Add(TemplateObjectExpr{std::move(quasis)}, origin);
  }
  // The same native binding update represents the conversion in both
  // ordinary expressions and the eager operand forest of an array.
  ExprId LowerCellPostfix(const CellPostfix& cell, TreeOriginId origin) {
    const bool decrement = std::get<analysis::ValueUnary>(graph_.ops[cell.update.value].operation).op ==
        analysis::UnaryOperator::kDecrement;
    return Add(UpdateExpr{CellSymbol(cell.load), decrement ? UpdateDirection::kDecrement :
        UpdateDirection::kIncrement, UpdateResult::kPostfix}, origin);
  }
  void LowerNested(analysis::OpId id) {
    if (const auto* arrays = ArrayInitializations(evaluation_)) {
      if (const auto* mutation = arrays->Mutation(id)) {
        if (graph_.ops[id.value].result == mutation->value) LowerMutation(*mutation);
        return;
      }
    }
    const auto i = id.value;
    const auto& op = graph_.ops[i]; const TreeOriginId origin{op.origin.value};
    Require(!forest_.operations[i], Error::kOwnership);
    if (const auto* site = TemplateSite(evaluation_, id))
      forest_.operations[i] = TemplateExpression(*site, origin);
    else if (const auto cell = AbsorbedCellPostfix(graph_, evaluation_, id))
      forest_.operations[i] = LowerCellPostfix(*cell, origin);
    else if (GuardedInput(evaluation_, id)) CheckedLoad(id, origin);
    else if (const auto* array = ArrayLiteralFor(evaluation_, id)) forest_.operations[i] = Array(*array, origin);
    else if (const auto* object = ObjectAt(id)) forest_.operations[i] = Object(*object, origin);
    else if (!std::holds_alternative<NoCall>(forest_.calls.operations[i]))
      forest_.operations[i] = Call(op, forest_.calls.operations[i], origin);
    else if (analysis::IsValueOperation<analysis::ValueObjectRest>(op.operation)) forest_.operations[i]=Rest(op,origin);
    else if (analysis::IsValueOperation<analysis::ValueModuleRead>(op.operation)) Module(i, op, origin);
    else if (const auto* load = std::get_if<analysis::SendableLoad>(&op.operation))
      forest_.operations[i] = InitializedSendableRead(i, *load, origin);
    else if (analysis::IsValueOperation<analysis::ValueClassCreation>(op.operation)) Class(i, op, origin);
    else {
      std::array<ExprId, kFixedExpressionOperands> operands{};
      Require(op.use_count <= operands.size(), Error::kUnsupportedOperation);
      for (std::uint32_t j = 0; j < op.use_count; ++j) {
        operands[j] = Use(analysis::UseId{op.first_use.value + j}, origin);
      }
      forest_.operations[i] = Lower(id, op, operands, origin, constants_.operations[i]);
    }
  }
  void CheckedLoad(analysis::OpId read, TreeOriginId origin) {
    const auto guard = *GuardedPeer(evaluation_, read);
    const TreeOriginId guard_origin{graph_.ops[guard.value].origin.value};
    const auto carried = CarriedBinding(read);
    const auto* module = std::get_if<SendableModuleReadConstant>(&constants_.operations[read.value]);
    const auto expression = Combine(InitializerReceiverLoad(constants_.invocation_owner, graph_.ops[read.value])
        ? Add(ThisExpr{owner_}, origin) : carried ? CarriedGuard(*carried, guard, origin, guard_origin) :
        module ? Add(SymbolExpr{ModuleReference(module->target), analysis::ModuleLoading::kOrdinary, module->domain}, origin) :
        Add(SymbolExpr{CellSymbol(read)}, origin), guard_origin);
    forest_.operations[read.value] = forest_.operations[guard.value] = expression;
  }
  void PrepareObjectDescriptors() {
    if (evaluation_.object_definitions.empty()) return;
    const auto* plan = constants_.object_descriptors;
    Require(plan && plan->MatchesConstants(graph_) &&
        plan->sites.size() == evaluation_.object_definitions.size() &&
        constants_.object_keys.size() == plan->state.properties.size(), Error::kOwnership);
    for (std::size_t i = 0; i < plan->sites.size(); ++i) {
      Require(plan->sites[i] == evaluation_.object_definitions[i], Error::kOwnership);
    }
    auto verified = VerifyObjectPropertyOrder(plan->state, plan->property_order.events);
    if (const auto* error = std::get_if<ObjectDescriptorError>(&verified)) {
      if (*error == ObjectDescriptorError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == ObjectDescriptorError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kOwnership;
    }

    for (std::size_t i = 0; i < plan->state.properties.size(); ++i) {
      const auto name = constants_.object_keys[i];
      Require(name.value < names_.size(), Error::kConstant);
      Require(names_[name.value] == plan->state.properties[i].key, Error::kConstant);
    }
    Reserve(object_sites_, plan->sites.size());
    for (std::size_t i = 0; i < plan->sites.size(); ++i) { object_sites_.push_back(i); }
    std::sort(object_sites_.begin(), object_sites_.end(), [&](auto a, auto b) {
      const auto& x = plan->sites[a]; const auto& y = plan->sites[b];
      return std::pair(x.creation, x.order) < std::pair(y.creation, y.order);
    });
  }
  const ObjectDescriptorBuffer* DescriptorBuffer(analysis::OpId allocation) {
    const auto* plan = constants_.object_descriptors;
    if (!plan || evaluation_.object_definitions.empty()) return nullptr;
    const auto found = std::lower_bound(plan->buffers.begin(), plan->buffers.end(), allocation,
        [&](const auto& buffer, auto id) { return buffer.allocation < id; });
    return found != plan->buffers.end() && found->allocation == allocation ? &*found : nullptr;
  }
  ExprId DescriptorObject(analysis::OpId allocation, TreeOriginId origin,
      std::span<const analysis::OpId> definitions = {}) {
    const auto& plan = *constants_.object_descriptors;
    const auto& state = plan.state;
    const auto& order = plan.property_order.events;
    const auto first = std::lower_bound(order.begin(), order.end(), allocation,
        [&](auto id, auto sought) { return state.properties[state.events[id.value].property.value].allocation < sought; });
    const auto start = static_cast<std::uint32_t>(forest_.properties.size());
    for (auto at = first; at != order.end(); ++at) {
      const auto& event = state.events[at->value];
      const auto& descriptor = state.properties[event.property.value];
      if (descriptor.allocation != allocation) break;
      const auto name = constants_.object_keys[event.property.value];
      const auto* data = std::get_if<ObjectDataWrite>(&event.value);
      const auto* mutation = std::get_if<ObjectMutationDefinition>(&event.value);
      if (data || mutation) {
        const auto operation = data ? data->operation : mutation->operation;
        Require(!definitions.empty() && definitions.front() == operation, Error::kOwnership);
        AppendObjectDefinition(operation);
        definitions = definitions.subspan(1);
        continue;
      }
      if (const auto* buffered = std::get_if<BufferPropertyIndex>(&event.value)) {
        const auto* buffer = std::get_if<AggregateConstant>(&constants_.operations[allocation.value]);
        Require(buffer && buffered->value < buffer->count, Error::kConstant);
        const auto& seed = constants_.properties[buffer->first + buffered->value];
        if (std::holds_alternative<BufferedAccessorConstant>(seed.value)) {
          Require(!buffered->value && start == forest_.properties.size() &&
              seed.key.value < names_.size() && names_[seed.key.value] == descriptor.key, Error::kConstant);
          DataProperty slot{seed.key, Literal(UndefinedLiteral{}, origin), origin};
          slot.effect = ObjectPropertyEffect::kEmptyAccessor;
          forest_.properties.push_back(slot);
          continue;
        }
        auto property = BufferedProperty(allocation, buffered->value,
            constants_.properties[buffer->first + buffered->value], origin);
        Require(property.key && property.key->value < names_.size() && names_[property.key->value] == descriptor.key, Error::kConstant);
        forest_.properties.push_back(std::move(property)); continue;
      }
      const auto* position = std::get_if<DefinitionOrder>(&event.position);
      Require(position, Error::kOwnership);
      const auto key = std::pair(allocation, *position);
      const auto found = std::lower_bound(object_sites_.begin(), object_sites_.end(), key,
          [&](auto index, auto sought) { const auto& site = plan.sites[index]; return std::pair(site.creation, site.order) < sought; });
      Require(found != object_sites_.end(), Error::kOwnership);
      const auto& site = plan.sites[*found];
      Require(std::pair(site.creation, site.order) == key, Error::kOwnership);
      const auto* computed = std::get_if<ComputedObjectMethod>(&event.value);
      const TreeOriginId installed{graph_.ops[site.definition.value].origin.value};
      std::optional<ExprId> computed_key;
      if (computed) {
        Require(site.key == MemberDefinitionKey{computed->key} &&
            site.members == computed->members, Error::kOwnership);
        if (std::holds_alternative<MethodDefinition>(site.members)) {
          Require(!definitions.empty() && definitions.front() == site.definition, Error::kOwnership);
          definitions = definitions.subspan(1);
        }
        computed_key = Use(computed->key.use, installed);
      } else {
        const auto expected = std::visit([](const auto& value) -> ObjectDescriptorValue { return value; }, site.members);
        Require(expected == event.value, Error::kOwnership);
      }
      forest_.SetInitializer(site.definition, PropertyId{static_cast<std::uint32_t>(forest_.properties.size())});
      for (const auto& method : site.Methods()) {
        if (!method.operation) continue;
        const auto id = *method.operation; const auto& op = graph_.ops[id.value];
        Require(!forest_.operations[id.value], Error::kOwnership);
        const auto value = Lower(id, op, {}, {op.origin.value}, constants_.operations[id.value]);
        Require(value.has_value(), Error::kOwnership); forest_.operations[id.value] = value;
        DataProperty property{computed ? std::nullopt : std::optional{name}, *value, installed};
        property.computed_key = computed_key;
        if (computed) {
          property.name_setting = analysis::PropertyNameSetting::kPropertyKey;
          forest_.operations[site.definition.value] = value;
        }
        switch (method.kind) {
          case abc::ClassMethodKind::kOrdinary: property.kind = ObjectPropertyKind::kMethod; break;
          case abc::ClassMethodKind::kGetter: property.kind = ObjectPropertyKind::kGetter; break;
          case abc::ClassMethodKind::kSetter: property.kind = ObjectPropertyKind::kSetter; break;
          case abc::ClassMethodKind::kGenerator:
          case abc::ClassMethodKind::kAsyncGenerator: throw Error::kUnsupportedOperation;
        }
        forest_.properties.push_back(std::move(property));
      }
    }
    // Fields after the last checked member installation remain with the same
    // literal proof. All earlier fields were consumed in descriptor order.
    for (const auto definition : definitions) {
      AppendObjectDefinition(definition);
    }
    return Add(ObjectExpr{{start, static_cast<std::uint32_t>(forest_.properties.size()) - start},
        AggregateKind::kObject, 0}, origin);
  }
  // A buffered key's value: its literal, or the FunctionExpr of the verified
  // child bound to this allocation and key ordinal (object-literal method).
  DataProperty BufferedProperty(analysis::OpId allocation, std::uint32_t ordinal,
                                const ConstantProperty& property, TreeOriginId origin) {
    Require(property.key.value < constants_.name_count, Error::kConstant);
    if (const auto* value = std::get_if<TreeLiteral>(&property.value))
      return {property.key, Add(*value, origin), origin};
    Require(std::holds_alternative<BufferedMethodConstant>(property.value), Error::kConstant);
    const std::pair key{allocation, ordinal};
    const auto found = std::lower_bound(evaluation_.functions.begin(), evaluation_.functions.end(), key,
        [&](const FunctionBinding& binding, const auto& sought) { return binding.Key() < sought; });
    Require(found != evaluation_.functions.end() && found->Key() == key && found->child != owner_, Error::kOwnership);
    ++built_functions_;
    const CaptureRange captures{static_cast<std::uint32_t>(forest_.closure_captures.size()),
        static_cast<std::uint32_t>(found->captures.size())};
    for (const auto cell : found->captures) {
      Require(cell.value < forest_.bindings.cells.size(), Error::kBinding);
      forest_.closure_captures.push_back(forest_.bindings.cells[cell.value]);
    }
    DataProperty result{property.key, Add(FunctionExpr{found->child, captures}, origin), origin};
    result.kind = ObjectPropertyKind::kMethod;
    return result;
  }
  PropertyRange BufferedProperties(analysis::OpId allocation, const ExpressionConstant& constant, TreeOriginId origin) {
    const auto* object = std::get_if<AggregateConstant>(&constant);
    Require(object != nullptr, Error::kConstant);
    const PropertyRange properties{static_cast<std::uint32_t>(forest_.properties.size()), object->count};
    for (std::uint32_t i = 0; i < object->count; ++i) {
      const auto& property = constants_.properties[object->first + i];
      Require(std::holds_alternative<TreeLiteral>(property.value) || object->kind == AggregateKind::kObject, Error::kConstant);
      forest_.properties.push_back(BufferedProperty(allocation, i, property, origin));
    }
    return properties;
  }
  void AppendObjectDefinition(analysis::OpId id, std::uint32_t elisions = 0) {
    const auto& op = graph_.ops[id.value];
    const auto* copy = std::get_if<analysis::ValueCopyProperties>(&op.operation);
    const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
    const auto name = copy || computed ? std::optional<NameId>{} :
        std::optional{std::get<NameId>(constants_.operations[id.value])};
    const TreeOriginId field_origin{op.origin.value};
    // A literal key/value is an original operand occurrence, just like a
    // call argument. Its assigned snapshot belongs to that exact use.
    const auto computed_key = computed
        ? std::optional{Use({op.first_use.value + 1}, field_origin)} : std::nullopt;
    auto value = Use({op.first_use.value + (computed ? 2U : 1U)}, field_origin);
    const auto effects = LiteralSelectionsForField(evaluation_, id);
    for (auto effect = effects.rbegin(); effect != effects.rend(); ++effect) {
      const auto& selection = effect->selection;
      const auto branch = selection.branch;
      const TreeOriginId origin{graph_.ops[branch.value].origin.value};
      Require(forest_.operations[branch.value].has_value(), Error::kOwnership);
      const auto condition = *forest_.operations[branch.value];
      const bool reversed = !polarity_.empty() && polarity_[branch.value] == BranchPolarity::kFallthrough;
      const auto arm = [&](const DiscardedSelectionArm& path) -> std::optional<ExprId> {
        std::optional<ExprId> tail;
        for (auto root = path.roots.rbegin(); root != path.roots.rend(); ++root) {
          const auto expression = forest_.operations[root->value];
          Require(expression.has_value(), Error::kOwnership);
          tail = tail ? Add(SequenceExpr{*expression, *tail}, origin) : *expression;
        }
        return tail;
      };
      const auto yes = arm(selection.arms[reversed ? 1 : 0]);
      const auto no = arm(selection.arms[reversed ? 0 : 1]);
      Require(yes || no, Error::kOwnership);
      const auto prefix = yes && no ? Add(ConditionalExpr{condition, *yes, *no}, origin)
          : yes ? Add(LogicalExpr{TreeLogical::kAnd, condition, *yes}, origin)
                : Add(LogicalExpr{TreeLogical::kOr, condition, *no}, origin);
      value = Add(SequenceExpr{prefix, value}, field_origin);
    }
    if (id.value < evaluation_.literal_fields.fields.size()) {
      const auto range = evaluation_.literal_fields.fields[id.value];
      for (std::size_t p = range.count; p; --p) {
        const auto root = evaluation_.literal_fields.prefixes[range.first + p - 1];
        value = Add(SequenceExpr{PrefixExpression(root), value}, field_origin);
      }
    }
    Require(forest_.properties.size() < forest_.properties.capacity(), Error::kResourceLimit);
    const PropertyId property{static_cast<std::uint32_t>(forest_.properties.size())};
    const auto* own = std::get_if<analysis::ValueOwnWrite>(&op.operation);
    const bool late_key = HasLateComputedKey(&*evaluation_.literals, id);
    const bool native_key = IsModuleFamilyDestination(constants_.destination);
    Require(!late_key || native_key || ObjectSpreads(evaluation_.call_spread_contract),
        Error::kUnsupportedOperation);
    const auto coercion = !late_key ? PropertyKeyCoercion::kBeforeValue :
        native_key ? PropertyKeyCoercion::kAfterValue : PropertyKeyCoercion::kPortableAfterValue;
    const auto effect = copy && copy->kind == analysis::ObjectMutationKind::kSetPrototype ?
        ObjectPropertyEffect::kSetPrototype : ObjectPropertyEffect::kDefine;
    forest_.properties.push_back({name, value, field_origin,
        own ? own->name_setting : computed ? computed->name_setting : analysis::PropertyNameSetting::kNone,
        effect, computed_key, ObjectPropertyKind::kData, coercion, elisions});
    forest_.SetInitializer(id, property);
    forest_.operations[id.value] = value;
  }
  ExprId Object(const ObjectInit& object, TreeOriginId origin) {
    if (DescriptorBuffer(object.allocation))
      return DescriptorObject(object.allocation, origin,
          std::span(evaluation_.literals->definitions).subspan(object.first, object.count));
    const auto* allocation = std::get_if<analysis::ValueObjectAllocation>(&graph_.ops[object.allocation.value].operation);
    const auto kind = allocation ? AggregateKind::kObject : AggregateKind::kArray;
    const AggregateConstant* buffer = nullptr;
    const auto* array = std::get_if<analysis::ValueArrayAllocation>(&graph_.ops[object.allocation.value].operation);
    if ((allocation && allocation->literal) || (array && array->literal)) {
      buffer = std::get_if<AggregateConstant>(&constants_.operations[object.allocation.value]);
      Require(buffer && buffer->kind == kind, Error::kConstant);
    }
    const auto prefix = buffer ? buffer->count : 0;
    std::pmr::vector<std::optional<analysis::OpId>> writes{&scratch_};
    std::pmr::vector<std::uint32_t> order{&scratch_};
    Reserve(writes, static_cast<std::size_t>(prefix) + object.count);
    writes.resize(prefix);
    Reserve(order, prefix);
    const auto key = [&](std::uint32_t index) -> std::u16string_view {
      const auto name = constants_.properties[buffer->first + index].key;
      Require(name.value < names_.size(), Error::kConstant);
      return names_[name.value];
    };
    if (!names_.empty()) {
      for (std::uint32_t i = 0; i < prefix; ++i) { order.push_back(i); }
      std::sort(order.begin(), order.end(), [&](auto a, auto b) {
        const auto x = key(a), y = key(b);
        return x == y ? a < b : x < y;
      });
    }
    // LiteralPlan proves no observation before initialization finishes. Buffer
    // values are primitive, so an overwritten buffer value has no effect. Keep
    // its original key position, but never reorder two own-definition RHSs.
    // Last duplicate buffer occurrence is essential: a later primitive entry
    // must not overwrite a relocated RHS. O((P+D) log(P+1)), no per-write scan.
    std::size_t next = 0;
    for (std::uint32_t i = 0; i < object.count; ++i) {
      const auto id = evaluation_.literals->definitions[object.first + i];
      const auto* name = std::get_if<NameId>(&constants_.operations[id.value]);
      const bool spread=analysis::IsValueOperation<analysis::ValueCopyProperties>(graph_.ops[id.value].operation);
      const bool computed=analysis::IsValueOperation<analysis::ValueComputedOwnWrite>(graph_.ops[id.value].operation);
      Require(spread || computed || (name && name->value < constants_.name_count), Error::kConstant);
      std::size_t destination = writes.size();
      if (array) {
        const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&graph_.ops[id.value].operation);
        Require(indexed && indexed->index >= next && indexed->index < UINT32_MAX, Error::kConstant);
        // Keep only present elements. An index beyond the buffer appends a
        // property, regardless of the width of the gap in the array.
        if (indexed->index < prefix) destination = indexed->index;
        next = static_cast<std::size_t>(indexed->index) + 1;
      } else if (!spread && !computed && !order.empty()) {
        Require(name->value < names_.size(), Error::kConstant);
        const std::u16string_view sought = names_[name->value];
        const auto found = std::upper_bound(order.begin(), order.end(), sought,
            [&](auto text, auto index) { const auto other = key(index); return text < other; });
        if (found != order.begin()) {
          const auto index = *(found - 1); const auto text = key(index);

          if (text == sought && index >= next) destination = index;
        }
      }
      if (destination == writes.size()) writes.push_back(id);
      else writes[destination] = id;
      if (!array) next = destination + 1;
    }
    const PropertyRange range{static_cast<std::uint32_t>(forest_.properties.size()),
                              static_cast<std::uint32_t>(writes.size())};
    std::uint32_t next_index = 0, elisions = 0;
    for (std::size_t i = 0; i < writes.size(); ++i) {
      if (!writes[i]) {
        const auto& property = constants_.properties[buffer->first + i];
        forest_.properties.push_back(BufferedProperty(object.allocation, static_cast<std::uint32_t>(i), property, origin));
        if (array) ++next_index;
        continue;
      }
      // A later own definition replacing a buffered method would drop that
      // method child from the literal; keep the original refusal instead.
      Require(i >= prefix || std::holds_alternative<TreeLiteral>(constants_.properties[buffer->first + i].value), Error::kOwnership);
      std::uint32_t gap = 0;
      if (array) {
        const auto index = std::get<analysis::ValueIndexedWrite>(graph_.ops[writes[i]->value].operation).index;
        gap = index - next_index;
        next_index = index + 1;
        elisions += gap;
      }
      AppendObjectDefinition(*writes[i], gap);
    }
    return Add(ObjectExpr{range, kind, prefix, elisions}, origin);
  }
  ExprId Array(const ArrayInitialization& array, TreeOriginId origin) {
    const auto* proof = ArrayInitializations(evaluation_);
    Require(proof != nullptr, Error::kOwnership);
    std::vector<ExprId> elements;
    Reserve(elements, static_cast<std::size_t>(array.buffered) + array.count);
    if (array.buffered) {
      const auto* buffer = std::get_if<AggregateConstant>(&constants_.operations[array.allocation.value]);
      Require(buffer && buffer->kind == AggregateKind::kArray && buffer->count == array.buffered,
          Error::kConstant);
      for (std::uint32_t i = 0; i < array.buffered; ++i) {
        const auto* literal = std::get_if<TreeLiteral>(&constants_.properties[buffer->first + i].value);
        Require(literal != nullptr, Error::kConstant);
        const auto value = Literal(*literal, origin);
        elements.push_back(Add(ArrayElement{ArrayValueElement{value}}, origin));
      }
    }
    for (std::uint32_t i = 0; i < array.count; ++i) {
      const auto& step = proof->steps[array.first + i];
      if (!step.value) continue;
      const TreeOriginId site{graph_.ops[step.operation.value].origin.value};
      std::optional<ExprId> offset;
      if (step.kind == ArrayStepKind::kOffsetSpread) {
        // The invocation belongs before allocation. Never replay it in the spread.
        const analysis::UseId use{graph_.ops[step.operation.value].first_use.value + 1};
        const auto start = ResolveEvaluationOperand(evaluation_, graph_.uses[use.value].operand);
        const auto* saved = std::get_if<analysis::ValueId>(&start);
        Require(saved && HasRetainedEvaluationValue(graph_, evaluation_, *saved), Error::kUnavailableValue);
        offset = Use(use, site);
        Require(std::holds_alternative<SymbolExpr>(forest_.expressions[offset->value].expression),
            Error::kUnavailableValue);
      }
      const auto value = Use(*step.value, site);
      const auto element = step.kind == ArrayStepKind::kSpread || offset
          ? Add(ArrayElement{ArraySpreadElement{value}, step.elisions_before, offset}, site)
          : Add(ArrayElement{ArrayValueElement{value}, step.elisions_before}, site);
      forest_.operations[step.operation.value] = element; elements.push_back(element);
    }
    const ArgumentRange range{static_cast<std::uint32_t>(arguments_.size()),
        static_cast<std::uint32_t>(elements.size())};
    Require(elements.size() <= arguments_.capacity() - arguments_.size(), Error::kResourceLimit);
    arguments_.insert(arguments_.end(), elements.begin(), elements.end());
    return Add(ArrayExpr{range, array.buffered, array.trailing_elisions}, origin);
  }
  ExprId Call(const analysis::ValueOp& op, const CallBinding& binding, TreeOriginId origin) {
    const bool member = std::holds_alternative<MemberCall>(binding);
    const bool hosted = std::holds_alternative<HostedReceiverCall>(binding);
    const bool joined = std::holds_alternative<JoinedReceiverCall>(binding);
    const bool guarded = member && std::get<MemberCall>(binding).guarded;
    const auto callee = Use(op.first_use, origin);
    std::optional<ExprId> receiver;
    if (hosted || joined) receiver = Use(analysis::UseId{op.first_use.value + 1}, origin);
    const auto spread = member ? std::get<MemberCall>(binding).array :
        (std::holds_alternative<ValueCall>(binding) ? std::get<ValueCall>(binding).array : std::nullopt);
    // Guarded and ordinary calls use the same verified private argument
    // carrier. Guarded calls can be emitted only by the optional projection.
    const auto reference = guarded ? CallReference::kGuardedMember :
        member ? CallReference::kMember : CallReference::kValue;
    if (guarded)
      Require(std::holds_alternative<SymbolExpr>(forest_.expressions[callee.value].expression), Error::kOwnership);
    if (spread) {
      const auto array = Use(analysis::UseId{op.first_use.value + 2}, origin);
      return Add(CallExpr{callee, {}, reference, array}, origin);
    }
    if (const auto* construct = std::get_if<ConstructCall>(&binding); construct && construct->array) {
      if (construct->form == ArrayArgumentForm::kHostConstructApply) {
        const auto array = Use(analysis::UseId{op.first_use.value + 1}, origin);
        return Add(ConstructExpr{callee, ArrayArguments{array, ArrayArgumentForm::kHostConstructApply}}, origin);
      }
      if (evaluation_.operations[construct->array->value].kind == EvaluationKind::kRoot) {
        Require(forest_.operations[construct->array->value].has_value(), Error::kOwnership);
        const auto& original = forest_.expressions[forest_.operations[construct->array->value]->value].expression;
        const auto* array = std::get_if<ObjectExpr>(&original);
        Require((array && array->kind == AggregateKind::kArray && !array->elisions) ||
            std::holds_alternative<EmptyArrayExpr>(original), Error::kOwnership);
        const auto count = array ? array->properties.count : 0;
        const ArgumentRange arguments{static_cast<std::uint32_t>(arguments_.size()), count};
        for (std::uint32_t i = 0; i < count; ++i) {
          const auto base = Operand(graph_.uses[op.first_use.value + 1].operand, origin);
          const auto key = Literal(NumberLiteral{std::bit_cast<std::uint64_t>(static_cast<double>(i))}, origin);
          const auto member = Add(MemberExpr{base, ComputedKey{key}}, origin);
          Require(arguments_.size() < arguments_.capacity(), Error::kResourceLimit);
          arguments_.push_back(member);
        }
        return Add(ConstructExpr{callee, arguments}, origin);
      }
      const auto array = Use(analysis::UseId{op.first_use.value + 1}, origin);
      return Add(ConstructExpr{callee, ArrayArguments{array, construct->form}}, origin);
    }
    // The proved member reference owns its base. Do not create an orphan syntax
    // node for the raw receiver occurrence or evaluate that base a second time.
    constexpr std::uint32_t kValuePrefix = 1;
    constexpr std::uint32_t kMemberPrefix = 2;
    const auto prefix = (member || receiver) ? kMemberPrefix : kValuePrefix;
    const ArgumentRange arguments{static_cast<std::uint32_t>(arguments_.size()), op.use_count - prefix};
    for (std::uint32_t ordinal = prefix; ordinal < op.use_count; ++ordinal) {
      Require(arguments_.size() < arguments_.capacity(), Error::kResourceLimit);
      const analysis::UseId use{op.first_use.value + ordinal};
      auto value = Use(use, origin);
      const auto prefixes = evaluation_.argument_prefixes.For(use);
      for (auto it = prefixes.rbegin(); it != prefixes.rend(); ++it) {
        value = Add(SequenceExpr{PrefixExpression(*it), value}, origin);
      }
      arguments_.push_back(value);
    }
    if (std::holds_alternative<ConstructCall>(binding))
      return Add(ConstructExpr{callee, arguments}, origin);
    if (receiver) return Add(ExplicitReceiverCallExpr{callee, *receiver, arguments,
        joined ? ReceiverCallSurface::kGroupedOptional :
        std::get<analysis::ValueInvoke>(op.operation).form == analysis::CallArgumentForm::kApplyArray ?
            ReceiverCallSurface::kHostApply : ReceiverCallSurface::kHost}, origin);
    return Add(CallExpr{callee, arguments, reference}, origin);
  }
  ExprId PrefixExpression(analysis::OpId root) {
    const auto expression = forest_.operations[root.value];
    Require(expression.has_value(), Error::kOwnership);
    if (!evaluation_.operations[root.value].temporary) return *expression;
    const auto& operation = graph_.ops[root.value];
    Require(operation.result.has_value(), Error::kBinding);
    const auto& binding = forest_.bindings.values[operation.result->value];
    if (std::holds_alternative<NativeReceiverBinding>(binding)) return *expression;
    const auto* symbol = std::get_if<SymbolId>(&binding);
    Require(symbol, Error::kBinding);
    if (IsInvocationBinding(forest_.bindings.symbols[symbol->value])) return *expression;
    return Add(AssignmentExpr{SymbolTarget{*symbol}, *expression}, {operation.origin.value});
  }
  template <class T, class A> void Reserve(std::vector<T, A>& values, std::size_t count) {
    values.reserve(count);
  }
  ExprId Add(TreeExpression expression, TreeOriginId origin) {
    Require(GrowSyntax(forest_.expressions, 1), Error::kResourceLimit);
    const ExprId id{static_cast<std::uint32_t>(forest_.expressions.size())};
    forest_.expressions.push_back({std::move(expression), origin});
    return id;
  }
  ExprId Literal(TreeLiteral value, TreeOriginId origin) {
    return Add(std::move(value), origin);
  }
  ExprId Combine(ExprId expression, TreeOriginId origin) {
    // An identity lowered from its own literal already owns this site.
    // Keep its single original origin so a displaced expression can identify
    // the precise operation for a separately verified continuation retry.
    if (forest_.expressions[expression.value].origin == origin) return expression;
    Require(forest_.origins.size() < forest_.origins.capacity() &&
            origin_parts_.capacity() - origin_parts_.size() >= 2,
            Error::kResourceLimit);
    const auto first = static_cast<std::uint32_t>(origin_parts_.size());
    // Keep the expression's prior anchor first, including for nested
    // combinations. The failed-expression census follows this chain.
    origin_parts_.push_back(forest_.expressions[expression.value].origin);
    origin_parts_.push_back(origin);
    const TreeOriginId combined{static_cast<std::uint32_t>(forest_.origins.size())};
    forest_.origins.emplace_back(CombinedOrigin{first, 2});
    forest_.expressions[expression.value].origin = combined;
    return expression;
  }
  ExprId RepeatLeaf(ExprId expression) {
    // Predicate expansion may repeat only already evaluated bindings/literals.
    // Clone leaves, not IDs: final executable syntax must remain an owned tree.
    const auto node = forest_.expressions[expression.value];
    Require(std::holds_alternative<TreeLiteral>(node.expression) ||
            std::holds_alternative<SymbolExpr>(node.expression) ||
            std::holds_alternative<ThisExpr>(node.expression), Error::kOwnership);
    return Add(node.expression, node.origin);
  }
  ExprId SelectionValue(analysis::OpId branch) const {
    // Before a projected selection binds both arms, the branch slot may
    // contain only its predicate (for example when one arm owns a try).
    // Let statement planning retain the original control and phi copies.
    Require(branch.value < selection_indices_.size() && selection_indices_[branch.value] &&
        selection_built_[*selection_indices_[branch.value]] && forest_.operations[branch.value],
        Error::kUnavailableValue);
    return *forest_.operations[branch.value];
  }
  ExprId Operand(const analysis::ValueOperand& operand, TreeOriginId origin) {
    const auto resolved = source_operands_.Resolve(operand);
    return std::visit([&](const auto& value) -> ExprId {
      using T = std::decay_t<decltype(value)>;
      if constexpr (!std::is_same_v<T, analysis::ValueId>) {
        const auto literal = OperandLiteral(value);
        Require(literal.has_value(), Error::kUnsupportedOperation);
        return Literal(*literal, origin);
      } else {
        Require(value.value < forest_.bindings.values.size(), Error::kBinding);
        if (const auto saved = SavedTransport(graph_, evaluation_, value)) {
          const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[saved->value]);
          Require(symbol != nullptr, Error::kBinding);
          return Add(SymbolExpr{*symbol}, origin);
        }
        if (!evaluation_.logical_values.empty() && evaluation_.logical_values[value.value] && !SavedSelection(evaluation_, value)) {
          return SelectionValue(*evaluation_.logical_values[value.value]);
        }
        const auto& binding = forest_.bindings.values[value.value];
        if (const auto* symbol = std::get_if<SymbolId>(&binding))
          return Add(SymbolExpr{*symbol}, origin);
        if (std::holds_alternative<NewTargetEntryBinding>(binding)) return Add(NewTargetExpr{owner_}, origin);
        if (std::holds_alternative<UndefinedLocalBinding>(binding)) return Literal(UndefinedLiteral{}, origin);
        if (std::holds_alternative<NativeReceiverBinding>(binding)) return Add(ThisExpr{owner_}, origin);
        if (std::holds_alternative<ReceiverEntryBinding>(binding)) {
          // The VM derived entry slot contains undefined until super assigns
          // a new SSA result. Reading it is not native JS's throwing `this`.
          // Tree operands recheck this leaf against the actual callable owner.
          if (callable_ == CallableKind::kDerivedConstructor) return Literal(UndefinedLiteral{}, origin);
          return Add(ThisExpr{owner_}, origin);
        }
        const auto* result = std::get_if<analysis::OpResult>(&graph_.values[value.value].origin);
        Require(result && result->op.value < forest_.operations.size() &&
                (evaluation_.operations[result->op.value].kind == EvaluationKind::kInline ||
                 evaluation_.operations[result->op.value].kind == EvaluationKind::kLogicalLeft ||
                 evaluation_.operations[result->op.value].kind == EvaluationKind::kNestedLiteral) &&
                forest_.operations[result->op.value].has_value(), Error::kUnavailableValue);
        return *forest_.operations[result->op.value];
      }
    }, resolved);
  }
  ExprId Use(analysis::UseId use, TreeOriginId origin) {
    if (const auto assignment = AssignmentProducer(evaluation_, use)) {
      Require(forest_.operations[assignment->value].has_value(), Error::kUnavailableValue);
      return *forest_.operations[assignment->value];
    }
    const auto& operand = graph_.uses[use.value].operand;
    const auto resolved = ResolveEvaluationOperand(evaluation_, operand);
    const auto* value = std::get_if<analysis::ValueId>(&resolved);
    if (value && SavedTransport(graph_, evaluation_, *value)) {
      const auto carrier = std::get<analysis::OpResult>(graph_.values[value->value].origin).op;
      if (evaluation_.phase_transports[carrier.value] == use) {
        Require(forest_.operations[carrier.value].has_value(), Error::kUnavailableValue);
        return *forest_.operations[carrier.value];
      }
    }
    if (value && SavedSelection(evaluation_, *value)) {
      const auto branch = *evaluation_.logical_values[value->value];
      if (evaluation_.operations[branch.value].consumer == use) {
        const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[value->value]);
        Require(symbol != nullptr, Error::kBinding);
        return Add(AssignmentExpr{SymbolTarget{*symbol}, SelectionValue(branch)},
            TreeOriginId{graph_.ops[branch.value].origin.value});
      }
    }
    const auto* source = value ? std::get_if<analysis::OpResult>(&graph_.values[value->value].origin) : nullptr;
    if (source && evaluation_.operations[source->op.value].kind == EvaluationKind::kPredicateSnapshot &&
        evaluation_.operations[source->op.value].consumer == use) {
      if (std::holds_alternative<NativeReceiverBinding>(forest_.bindings.values[value->value])) {
        Require(forest_.operations[source->op.value].has_value(), Error::kBinding);
        return *forest_.operations[source->op.value];
      }
      const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[value->value]);
      Require(symbol && forest_.operations[source->op.value], Error::kBinding);
      if (IsInvocationBinding(forest_.bindings.symbols[symbol->value]))
        return *forest_.operations[source->op.value];
      return Add(AssignmentExpr{SymbolTarget{*symbol}, *forest_.operations[source->op.value]},
          TreeOriginId{graph_.ops[source->op.value].origin.value});
    }
    return Operand(operand, origin);
  }
  ExprId IntegerOperand(ExprId expression, const analysis::ValueOperand& original) {
    if (!ErasableNaN(original)) return expression;
    auto* literal = std::get_if<TreeLiteral>(&forest_.expressions[expression.value].expression);
    auto* number = literal ? std::get_if<NumberLiteral>(literal) : nullptr;
    Require(number && number->bits == std::get<analysis::Float64Bits>(original).value, Error::kOwnership);
    number->bits = CanonicalNaNBits();
    return expression;
  }
  ExprId Unary(analysis::UnaryOperator operation, ExprId input,
               const analysis::ValueOperand& original, TreeOriginId origin) {
    using U = analysis::UnaryOperator;
    using B = analysis::BinaryOperator;
    const auto unary = [&](TreeUnary kind, ExprId operand) {
      return Add(UnaryExpr{kind, operand}, origin);
    };
    switch (operation) {
      case U::kTemplateObject: case U::kToPropertyKey: throw Error::kUnsupportedOperation;
      case U::kLegacyNegate:
        Require(LegacyNegationEvaluation(graph_, original, arithmetic_), Error::kUnsupportedOperation);
        return unary(TreeUnary::kNegate, input);
      case U::kNegate: return unary(TreeUnary::kNegate, input);
      case U::kBitNot: return unary(TreeUnary::kBitNot, IntegerOperand(input, original));
      case U::kLogicalNot: return unary(TreeUnary::kNot, input);
      case U::kTypeOf: return unary(TreeUnary::kTypeof, input);
      case U::kToNumber: return unary(TreeUnary::kPlus, input);
      case U::kToBoolean:
        // Typed boolean producers already perform this conversion. Preserve
        // their single evaluation and combine origins; do not infer from text.
        return BooleanEvaluation(graph_, original) ? Combine(input, origin)
            : unary(TreeUnary::kNot, unary(TreeUnary::kNot, input));
      case U::kFalseOrZero:
      case U::kTrueOrNonzeroNumber: {
        if (BooleanEvaluation(graph_, original))
          return operation == U::kFalseOrZero ? unary(TreeUnary::kNot, input) : Combine(input, origin);
        const auto repeated = RepeatLeaf(input);
        const auto boolean = Literal(BooleanLiteral{operation == U::kTrueOrNonzeroNumber}, origin);
        const auto left = Add(BinaryExpr{B::kStrictEqual, input, boolean}, origin);
        const auto zero = Literal(IntegerLiteral{0}, origin);
        if (operation == U::kFalseOrZero) {
          const auto right = Add(BinaryExpr{B::kStrictEqual, repeated, zero}, origin);
          return Add(LogicalExpr{TreeLogical::kOr, left, right}, origin);
        }
        Require(constants_.number_type_text && constants_.number_type_text->value < constants_.text_count,
                Error::kConstant);
        const auto third = RepeatLeaf(input);
        const auto type = unary(TreeUnary::kTypeof, repeated);
        const auto number = Literal(*constants_.number_type_text, origin);
        const auto is_number = Add(BinaryExpr{B::kStrictEqual, type, number}, origin);
        const auto nonzero = Add(BinaryExpr{B::kStrictNotEqual, third, zero}, origin);
        const auto right = Add(LogicalExpr{TreeLogical::kAnd, is_number, nonzero}, origin);
        return Add(LogicalExpr{TreeLogical::kOr, left, right}, origin);
      }
      case U::kToNumeric:
        if (NumberEvaluation(graph_, original)) return Combine(input, origin);
        // General conversion is handled by private postfix storage above.
        // Identity must still follow an input fact, never the later consumer.
        throw Error::kUnsupportedOperation;
      case U::kIncrement: case U::kDecrement:
        throw Error::kUnsupportedOperation;
    }
    throw Error::kUnsupportedOperation;
  }
  SymbolId CellSymbol(analysis::OpId op) {
    Require(bool(evaluation_.cells) && op.value < evaluation_.cells->cells.operations.size(), Error::kBinding);
    const auto cell = evaluation_.cells->cells.operations[op.value];
    Require(cell && cell->value < forest_.bindings.cells.size(), Error::kBinding);
    return forest_.bindings.cells[cell->value];
  }
  std::size_t CarriedStoreCount() {
    const auto& carried = constants_.carried_cells;
    if (!carried) return 0;
    Require(carried->owner == owner_ && carried->revision == graph_.revision &&
        carried->cfg_revision == graph_.cfg_revision && evaluation_.cells &&
        (!carried->cells.empty() || !carried->local_slots.empty()) &&
        (carried->cells.empty() || evaluation_.cells->incoming == IncomingCells::kConditional),
        Error::kBinding);
    Require(carried->value_key.value < names_.size() && carried->value_key.value < constants_.name_count &&
        names_[carried->value_key.value] == u"0", Error::kConstant);
    const auto& plan = evaluation_.cells->cells;
    std::size_t stores = 0;
    const auto count = [&](std::span<const CellId> cells, bool incoming) {
      std::optional<CellId> previous;
      for (const auto cell : cells) {
        Require((!previous || *previous < cell) && cell.value < plan.cells.size(), Error::kBinding);
        const auto& row = plan.cells[cell.value];
        Require((incoming ? std::holds_alternative<IncomingCell>(row.storage)
                          : std::holds_alternative<AllocatedCell>(row.storage)) &&
            row.first <= plan.accesses.size() && row.count <= plan.accesses.size() - row.first,
            Error::kBinding);
        for (const auto& access : std::span(plan.accesses).subspan(row.first, row.count)) {
          Require(access.operation.value < evaluation_.operations.size(), Error::kBinding);
          // Payload updates need separately verified loads and stores.
          Require(evaluation_.operations[access.operation.value].kind != EvaluationKind::kCellUpdate,
                  Error::kUnsupportedOperation);
          stores += access.kind == CellAccessKind::kStore;
        }
        previous = cell;
      }
    };
    count(carried->cells, true);
    count(carried->local_slots, false);
    return stores;
  }
  std::optional<CarriedSlotBinding> CarriedBinding(analysis::OpId operation) {
    if (!constants_.carried_cells || operation.value >= evaluation_.cells->cells.operations.size()) return {};
    const auto cell = evaluation_.cells->cells.operations[operation.value];
    if (!cell) return {};
    const auto& carried = *constants_.carried_cells;
    const auto contains = [&](std::span<const CellId> cells) {
      return std::binary_search(cells.begin(), cells.end(), *cell,
          [&](CellId left, CellId right) { return left < right; });
    };
    if (!contains(carried.cells) && !contains(carried.local_slots)) return {};
    return CarriedSlotBinding{CellSymbol(operation), carried.value_key};
  }
  ExprId CarriedGuard(CarriedSlotBinding binding, analysis::OpId guard,
                      TreeOriginId read_origin, TreeOriginId guard_origin) {
    const auto* resolved = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&constants_.operations[guard.value]);
    const auto* operation = std::get_if<analysis::ValueGuard>(&graph_.ops[guard.value].operation);
    Require(operation && operation->name && resolved && *resolved && (*resolved)->spelling &&
        (*resolved)->original == *operation->name && (*resolved)->name.value < constants_.text_count,
        Error::kConstant);
    return EmitCarriedSlotGuardedRead(binding, read_origin, (*resolved)->name, guard_origin, read_origin,
        [&](TreeExpression expression, TreeOriginId origin) { return Add(std::move(expression), origin); });
  }
  ExprId CarriedStore(CarriedSlotBinding binding, analysis::OpId store, ExprId payload, TreeOriginId origin) {
    const auto result = store.value < evaluation_.assignment_consumers.size() &&
        evaluation_.assignment_consumers[store.value] ? CarriedStoreResult::kValue : CarriedStoreResult::kDiscarded;
    return EmitCarriedSlotStore(binding, payload, origin, result,
        [&](TreeExpression expression, TreeOriginId site) { return Add(std::move(expression), site); },
        [&](DataProperty property) {
          Require(forest_.properties.size() < forest_.properties.capacity(), Error::kResourceLimit);
          const PropertyId id{static_cast<std::uint32_t>(forest_.properties.size())};
          forest_.properties.push_back(std::move(property));
          return id;
        });
  }
  ExprId Rest(const analysis::ValueOp& op,TreeOriginId origin) {
    const auto& rest=std::get<analysis::ValueObjectRest>(op.operation);
    Require(rest.keys<std::numeric_limits<std::uint32_t>::max()&&op.use_count==rest.keys+1,Error::kOwnership);
    const auto source=Use(op.first_use,origin);
    // Operand subtrees may own their own argument ranges. Collect child IDs
    // before appending this window; never retain a range across nested growth.
    std::vector<ExprId> keys;Reserve(keys,rest.keys);
    for(std::uint32_t k=0;k<rest.keys;++k){keys.push_back(Use({op.first_use.value+k+1},origin));}
    Require(keys.size()<=arguments_.capacity()-arguments_.size(),Error::kResourceLimit);
    const ArgumentRange range{static_cast<std::uint32_t>(arguments_.size()),rest.keys};
    for(auto key:keys){arguments_.push_back(key);}
    return Add(ObjectRestExpr{source,range},origin);
  }
  std::optional<ExprId> Lower(analysis::OpId id, const analysis::ValueOp& op,
      const std::array<ExprId, kFixedExpressionOperands>& operands, TreeOriginId origin,
      const ExpressionConstant& constant) {
    if (PrivateLiteralStep(graph_, evaluation_, id)) {
      const auto* base = std::get_if<SymbolExpr>(&forest_.expressions[operands[0].value].expression);
      Require(base != nullptr, Error::kOwnership);
      const auto symbol = base->symbol;
      const auto computed = analysis::IsValueOperation<analysis::ValueComputedOwnWrite>(op.operation);
      const auto named = analysis::IsValueOperation<analysis::ValueOwnWrite>(op.operation);
      const auto* name = named ? std::get_if<NameId>(&constant) : nullptr;
      Require(!named || (name && name->value < constants_.name_count), Error::kConstant);
      const auto coercion = !HasLateComputedKey(&*evaluation_.literals, id)
          ? PropertyKeyCoercion::kBeforeValue : PropertyKeyCoercion::kPortableAfterValue;
      const auto first = static_cast<std::uint32_t>(forest_.properties.size());
      forest_.properties.push_back({{}, operands[0], origin});
      const auto* copy = std::get_if<analysis::ValueCopyProperties>(&op.operation);
      const auto effect = copy && copy->kind == analysis::ObjectMutationKind::kSetPrototype
          ? ObjectPropertyEffect::kSetPrototype : ObjectPropertyEffect::kDefine;
      forest_.properties.push_back({name ? std::optional{*name} : std::nullopt,
          operands[computed ? 2 : 1], origin, analysis::PropertyNameSetting::kNone,
          effect, computed ? std::optional{operands[1]} : std::nullopt,
          ObjectPropertyKind::kData, coercion});
      const auto replacement = Add(ObjectExpr{{first, 2}}, origin);
      return Add(AssignmentExpr{SymbolTarget{symbol}, replacement}, origin);
    }
    return std::visit([&](const auto& operation) -> std::optional<ExprId> {
      using T = std::decay_t<decltype(operation)>;
      if constexpr (std::is_same_v<T, analysis::ValueCopy>) {
        if (id.value < evaluation_.phase_transports.size() && evaluation_.phase_transports[id.value]) {
          // A logical projection owns its pure truth/branch sites at one root.
          // A conditional retains its separate scalar predicate at the branch
          // site; only its selected value root receives the transport origin.
          // A saved selection arrives as its save `($v = a || b)`, which
          // this copy's site joins.
          if (op.result && SavedTransport(graph_, evaluation_, *op.result)) {
            Require(std::holds_alternative<AssignmentExpr>(forest_.expressions[operands[0].value].expression), Error::kOwnership);
            return Combine(operands[0], origin);
          }
          if (std::holds_alternative<LogicalExpr>(forest_.expressions[operands[0].value].expression))
            return Combine(operands[0], origin);
          Require(std::holds_alternative<ConditionalExpr>(forest_.expressions[operands[0].value].expression), Error::kOwnership);
          forest_.expressions[operands[0].value].origin = origin;
          return operands[0];
        }
        const bool normalize = !evaluation_.integer_nans.empty() && evaluation_.integer_nans[id.value] == NaNProjection::kIntegerCoercion;
        return Combine(normalize ? IntegerOperand(operands[0], graph_.uses[op.first_use.value].operand) : operands[0], origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueFrameFunction>) {
        Require(forest_.bindings.self.has_value(), Error::kBinding);
        return Add(SymbolExpr{*forest_.bindings.self}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::SendableClassLoad>) {
        Require(bool(constants_.sendable_class_scope), Error::kUnsupportedOperation);
        const auto next = forest_.bindings.symbols.size() + modules_.size();
        Require(next < UINT32_MAX, Error::kResourceLimit);
        return Add(SymbolExpr{SymbolId{static_cast<std::uint32_t>(next)}}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueRestArguments>) {
        Require(operation.first_argument < forest_.bindings.parameter_count && op.use_count == 0 && op.result, Error::kBinding);
        return Add(SymbolExpr{SymbolId{operation.first_argument}}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueLexicalLoad>) {
        // A method's own receiver cell read as a super member receiver.
        const auto carried = CarriedBinding(id);
        if (ReceiverCellLoad(graph_, evaluation_, callable_, id)) {
          Require(!carried, Error::kOwnership);
          return Add(ThisExpr{owner_}, origin);
        }
        if (carried) {
          // Unguarded payload reads must exclude Hole in the original domain.
          // Only the checked guard branch can observe uninitialized storage.
          Require(op.result && graph_.values[op.result->value].domain.IsLanguage(), Error::kUnsupportedOperation);
          return EmitCarriedSlotRead(*carried, origin,
              [&](TreeExpression expression, TreeOriginId site) { return Add(std::move(expression), site); });
        }
        return Add(SymbolExpr{CellSymbol(id)}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueLexicalStore>) {
        // A deferred first store is the binding's declaration, not a write.
        const auto& cells = evaluation_.cells;
        const auto cell = cells && id.value < cells->cells.operations.size() ? cells->cells.operations[id.value] : std::nullopt;
        const auto carried = CarriedBinding(id);
        if (cell && cell->value < cells->deferred.size() && cells->deferred[cell->value] == id) {
          Require(!carried, Error::kOwnership);
          forest_.SetInitialization(id, CellSymbol(id));
          return operands[0];
        }
        if (carried) {
          const auto* stored = std::get_if<analysis::ValueId>(&graph_.uses[op.first_use.value].operand);
          Require(!stored || graph_.values[stored->value].domain.IsLanguage(), Error::kUnsupportedOperation);
          return CarriedStore(*carried, id, operands[0], origin);
        }
        return Add(AssignmentExpr{SymbolTarget{CellSymbol(id)}, operands[0]}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueUnary>) {
        using U = analysis::UnaryOperator;
        if (operation.op == U::kToPropertyKey) {
          const auto* key = class_keys_ ? class_keys_->Conversion(id) : nullptr;
          Require(key ? CanEmitClassKeyTiming(class_keys_->Timing(key->creation, constants_.destination), constants_.destination) :
              IsSavedClassKey(graph_, id),
              Error::kUnsupportedOperation);
          const bool native = key && class_keys_->Timing(key->creation, constants_.destination) != ClassKeyTiming::kSaved;
          return Add(UnaryExpr{native ? TreeUnary::kClassKey : TreeUnary::kSavedPropertyKey, operands[0]}, origin);
        }
        if (NumericScratch(graph_, evaluation_, id)) {
          Require(id.value < forest_.bindings.updates.size() && forest_.bindings.updates[id.value], Error::kBinding);
          const auto symbol = *forest_.bindings.updates[id.value];
          // Ark publishes acc only on success and leaves the input register
          // unchanged. The comma owns one input evaluation and a native update
          // on this operation's private storage (its own result snapshot or
          // exclusive scratch); no helper call, user store or x +/- 1.
          const auto save = Add(AssignmentExpr{SymbolTarget{symbol}, operands[0]}, origin);
          // ToNumeric returns the postfix old value; only compiler scratch
          // receives the extra arithmetic result. Publication gates resources.
          // A postfix source's scratch keeps the update's own new value.
          auto direction = operation.op;
          if (operation.op == U::kToNumeric)
            if (const auto postfix = PostfixUpdateOf(graph_, evaluation_, id))
              direction = std::get<analysis::ValueUnary>(graph_.ops[postfix->value].operation).op;
          const auto update = Add(UpdateExpr{symbol, direction == U::kDecrement
              ? UpdateDirection::kDecrement : UpdateDirection::kIncrement,
              operation.op == U::kToNumeric ? UpdateResult::kPostfix : UpdateResult::kPrefix}, origin);
          return Add(SequenceExpr{save, update}, origin);
        }
        return Unary(operation.op, operands[0], graph_.uses[op.first_use.value].operand, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueAwait>)
        return Add(AwaitExpr{operands[0]}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueYield>)
        return Add(YieldExpr{operands[0], TreeYieldForm(operation.origin.Get().form)}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueBranch>) {
        const auto& input = graph_.uses[op.first_use.value].operand;
        const bool reverse = !polarity_.empty() && polarity_[id.value] == BranchPolarity::kFallthrough;
        using U = analysis::UnaryOperator;
        if (reverse && BooleanEvaluation(graph_, input)) {
          Require(operation.predicate == U::kFalseOrZero || operation.predicate == U::kTrueOrNonzeroNumber, Error::kOwnership);
          return Unary(operation.predicate == U::kFalseOrZero ? U::kTrueOrNonzeroNumber : U::kFalseOrZero, operands[0], input, origin);
        }
        const auto predicate = Unary(operation.predicate, operands[0], input, origin);
        // VM zero/true predicates are not complements over arbitrary JS values.
        // Negate the proven original test when the input is not boolean.
        return reverse ? Add(UnaryExpr{TreeUnary::kNot, predicate}, origin) : predicate;
      }
      else if constexpr (std::is_same_v<T, analysis::ValueBinary>) {
        const bool integer = IntegerCoercion(op.operation);
        const auto left = integer ? IntegerOperand(operands[0], graph_.uses[op.first_use.value].operand) : operands[0];
        const auto right = integer ? IntegerOperand(operands[1], graph_.uses[op.first_use.value + 1].operand) : operands[1];
        return Add(BinaryExpr{HoleSourceOperator(evaluation_.holes ? &*evaluation_.holes : nullptr, id, operation.op), left, right}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueHole>) {
        Require(evaluation_.holes && forest_.bindings.hole, Error::kBinding);
        return Add(SymbolExpr{*forest_.bindings.hole}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValuePrivateField>) {
        if (operation.action == analysis::PrivateFieldAction::kDefine) {
          Require(IsReceiverField(graph_, op, evaluation_.aliases), Error::kUnsupportedOperation);
          return Add(FieldDefinitionExpr{operands[0], operation.field, operands[1]}, origin);
        }
        const auto stored = operation.action == analysis::PrivateFieldAction::kWrite
            ? std::optional{operands[1]} : std::nullopt;
        return Add(PrivateFieldExpr{operation.field,operation.action,operands[0],stored},origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueNamedRead> ||
                         std::is_same_v<T, analysis::ValueNamedWrite>) {
        const auto* name = std::get_if<NameId>(&constant);
        Require(name && name->value < constants_.name_count, Error::kConstant);
        if constexpr (std::is_same_v<T, analysis::ValueNamedRead>)
          return Add(MemberExpr{operands[0], *name, operation.lookup}, origin);
        else
          return Add(AssignmentExpr{MemberTarget{operands[0], *name}, operands[1], operation.lookup}, origin);
      } else if constexpr (std::is_same_v<T, analysis::ValuePropertyRead>)
        return Add(MemberExpr{operands[0], ComputedKey{operands[1]}, operation.lookup}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValuePropertyDelete>)
        return Add(DeleteExpr{operands[0], ComputedKey{operands[1]}}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValuePropertyWrite>)
        return Add(AssignmentExpr{MemberTarget{operands[0], ComputedKey{operands[1]}}, operands[2], operation.lookup}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueString>) {
        const auto* text = std::get_if<TextId>(&constant);
        Require(text && text->value < constants_.text_count, Error::kConstant);
        if(operation.kind==analysis::PoolTextKind::kRegExp)return Add(RegExpExpr{*text,operation.flags},origin);
        return operation.kind == analysis::PoolTextKind::kBigInt ? Add(BigIntExpr{*text}, origin) : Literal(*text, origin);
      } else if constexpr (std::is_same_v<T, analysis::ValueGlobalRead>) {
        Require(operation.lookup == analysis::GlobalLookup::kName ||
            GlobalScripts(evaluation_.call_spread_contract), Error::kUnsupportedOperation);
        // Actual global scope is separately checked by the script certificate.
        const auto* name = std::get_if<NameId>(&constant);
        Require(name && name->value < constants_.name_count, Error::kConstant);
        return Add(GlobalNameExpr{*name, {}, operation.lookup == analysis::GlobalLookup::kName ? analysis::GlobalOp::kReadName : analysis::GlobalOp::kReadVar}, origin);
      } else if constexpr (std::is_same_v<T, analysis::ValueGlobalWrite>) {
        Require(GlobalScripts(evaluation_.call_spread_contract), Error::kUnsupportedOperation);
        // Scheduling a global commit does not establish its script scope.
        const auto* name = std::get_if<NameId>(&constant);
        Require(name && name->value < constants_.name_count, Error::kConstant);
        return Add(GlobalNameExpr{*name, operands[0], operation.operation}, origin);
      } else if constexpr (std::is_same_v<T, analysis::ValueThrow>) {
        if (operation.kind == analysis::ThrowKind::kNamedTdz) {
          const auto* name = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&constant);
          Require(operation.tdz_name && name && *name && (*name)->original == *operation.tdz_name,
                  Error::kConstant);
          return Add(NamedTdzExpr{(*name)->name}, origin);
        }
        return analysis::ThrowsIntrinsicTypeError(operation.kind) ? Add(PatternFailureExpr{},origin) : operands[0];
      } else if constexpr (std::is_same_v<T, analysis::ValueObjectRest>) {
        throw Error::kOwnership; // Variadic Rest owns a separately admitted window.
      } else if constexpr (std::is_same_v<T, analysis::ValueReturn>)return operands[0];
      else if constexpr (std::is_same_v<T, analysis::ValueJump> ||
                         std::is_same_v<T, analysis::ValueConcurrentNotification> || std::is_same_v<T, analysis::ValueDebugger>)
        return {};
      else if constexpr (std::is_same_v<T, analysis::ValueArrayAllocation>) {
        if (operation.literal) {
          const auto properties = BufferedProperties(id, constant, origin);
          return Add(ObjectExpr{properties, AggregateKind::kArray, properties.count}, origin);
        }
        return Add(EmptyArrayExpr{}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueThisProperty>) {
        const auto base=Add(ThisExpr{owner_},origin);
        MemberKey key;
        if(operation.name){const auto* name=std::get_if<NameId>(&constant);Require(name,Error::kConstant);key=*name;}
        else key=ComputedKey{operands[0]};
        if(analysis::WritesThisProperty(operation.kind))return Add(AssignmentExpr{MemberTarget{base,key},operands[operation.name?0:1]},origin);
        return Add(MemberExpr{base,key},origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueDynamicImport>) return Add(DynamicImportExpr{operands[0]}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueIteratorAcquire>) {
        // The host operation implements raw synchronous acquisition only.
        Require(operation.mode == analysis::IteratorMode::kSync, Error::kUnsupportedOperation);
        return Add(HostIteratorExpr{IteratorHostOperation::kAcquire, operands[0]}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueObjectCheck>) return Add(HostIteratorExpr{IteratorHostOperation::kCheckObject, operands[0]}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueArrayPattern>) {
        std::optional<TreeLiteral> fallback;
        if (operation.fallback) {
          const auto* text = std::get_if<TextId>(&constant);
          fallback = PatternDefaultLiteral(*operation.fallback, text ? std::optional{*text} : std::nullopt);
          Require(fallback && (!text || text->value < constants_.text_count), Error::kConstant);
        }
        return Add(ArrayPatternExpr{operation.action, operands[0], fallback}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueNewTarget>) return Add(NewTargetExpr{owner_, NewTargetForm::kInstruction}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueFrameThis>)
        return Add(ThisExpr{owner_}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueIterResult>) {
        const auto* keys = std::get_if<IterResultConstant>(&constant);
        Require(keys && keys->value.value < constants_.name_count &&
            keys->done.value < constants_.name_count && keys->value != keys->done, Error::kConstant);
        const auto done = BooleanEvaluation(graph_, ResolveEvaluationOperand(evaluation_, graph_.uses[op.first_use.value + 1].operand))
            ? operands[1] : Add(BinaryExpr{analysis::BinaryOperator::kStrictEqual, operands[1],
                Literal(BooleanLiteral{true}, origin)}, origin);
        const PropertyRange properties{static_cast<std::uint32_t>(forest_.properties.size()), IterResultConstant::kProperties};
        forest_.properties.push_back({keys->value, operands[0], origin});
        forest_.properties.push_back({keys->done, done, origin});
        return Add(ObjectExpr{properties}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueGlobalObject>)
        return Add(RealmObjectExpr{}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueSymbolConstructor>)
        return Add(SymbolConstructorExpr{}, origin);
      else if constexpr (std::is_same_v<T, analysis::ValueObjectAllocation>) {
        if (DescriptorBuffer(id)) return DescriptorObject(id, origin);
        if (operation.literal) {
          const auto properties = BufferedProperties(id, constant, origin);
          return Add(ObjectExpr{properties, AggregateKind::kObject, properties.count}, origin);
        }
        return Add(EmptyObjectExpr{}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueFunctionCreation>) {
        // Literal dependencies are constructed before ordinary roots. Binding
        // identity follows the original creation, never that AST build order.
        // Evaluation verification established the sorted, unique creation map.
        const auto found = std::lower_bound(evaluation_.functions.begin(), evaluation_.functions.end(), id,
            [&](const FunctionBinding& binding, analysis::OpId creation) {
              return binding.creation < creation;
            });
        Require(found != evaluation_.functions.end() && found->creation == id && found->child != owner_, Error::kOwnership);
        ++built_functions_;
        const auto& function = *found;
        const CaptureRange captures{static_cast<std::uint32_t>(forest_.closure_captures.size()),
            static_cast<std::uint32_t>(function.captures.size())};
        for (const auto cell : function.captures) {
          Require(cell.value < forest_.bindings.cells.size(), Error::kBinding);
          forest_.closure_captures.push_back(forest_.bindings.cells[cell.value]);
        }
        return Add(FunctionExpr{function.child, captures}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueComputedOwnWrite>) {
        Require(IsReceiverField(graph_, op, evaluation_.aliases), Error::kUnsupportedOperation);
        return Add(FieldDefinitionExpr{operands[0], ComputedKey{operands[1]}, operands[2]}, origin);
      }
      else if constexpr (std::is_same_v<T, analysis::ValueOwnWrite> ||
                         std::is_same_v<T, analysis::ValueIndexedWrite>) {
        const auto* name = std::get_if<NameId>(&constant);
        Require(name && name->value < constants_.name_count, Error::kConstant);
        if constexpr (std::is_same_v<T, analysis::ValueIndexedWrite>)
          Require(operation.kind == analysis::IndexedDefinition::kDefineField &&
              IsStagedLiteral(evaluation_.literals ? &*evaluation_.literals : nullptr, id),
              Error::kUnsupportedOperation);
        // CheckStagedLiteralNames proves the same existing writable buffer
        // slot for named and constant-index definitions.
        if (IsStagedLiteral(evaluation_.literals ? &*evaluation_.literals : nullptr, id))
          return Add(AssignmentExpr{MemberTarget{operands[0], *name}, operands[1]}, origin);
        Require(IsReceiverField(graph_, op, evaluation_.aliases), Error::kUnsupportedOperation);
        return Add(FieldDefinitionExpr{operands[0], *name, operands[1]}, origin);
      }
      else {
        static_assert(std::is_same_v<T, analysis::ValueCopyProperties> || std::is_same_v<T, analysis::ValueEnumeration> || std::is_same_v<T, analysis::ValueArraySpread> || std::is_same_v<T, analysis::ValueComputedOwnWrite> || std::is_same_v<T, analysis::ValueClassCreation> ||
                      std::is_same_v<T, analysis::ValueArgumentSnapshot> ||
                      std::is_same_v<T, analysis::ValueGuard> || std::is_same_v<T, analysis::ValueHole> ||
                      std::is_same_v<T, analysis::ValueModuleRead> ||
                      std::is_same_v<T, analysis::ValueModuleWrite> ||
                      std::is_same_v<T, analysis::ValueDefineAccessor> ||
                      std::is_same_v<T, analysis::ValueEnvironmentPush> || std::is_same_v<T, analysis::ValueEnvironmentPop> ||
                      std::is_same_v<T, analysis::ValueCurrentEnvironment> ||
                      std::is_same_v<T, analysis::CreatePrivateNames> ||
                      std::is_same_v<T, analysis::PushSendableEnvironment> || std::is_same_v<T, analysis::SendableLoad> ||
                      std::is_same_v<T, analysis::SendableStore> ||
                      std::is_same_v<T, analysis::ValueInvoke> || std::is_same_v<T, analysis::ValueSuperCall> || std::is_same_v<T, analysis::ValueSuperSpread> || std::is_same_v<T, analysis::ValueSuperCheck> || std::is_same_v<T, analysis::ValueConstruct> || std::is_same_v<T, analysis::ValueConstructApply> ||
                      std::is_same_v<T, analysis::ValueNop>);
        throw Error::kUnsupportedOperation;
      }
    }, op.operation);
  }

  const ExceptionResultStages* result_stages_ = nullptr;
  analysis::WorkBlockId result_entry_;
  std::vector<ExprId>* result_assignments_ = nullptr;
  std::optional<ExceptionResultStageIndex> result_index_;
  std::optional<ResultStageExpressions> result_emitter_;
  PhaseArena scratch_;
  std::pmr::vector<ExprId> arguments_{&scratch_};
  std::pmr::vector<TreeOriginId> origin_parts_{&scratch_};
  std::pmr::vector<std::optional<SymbolId>> postfix_values_{&scratch_};
  std::pmr::vector<std::uint8_t> result_references_{&scratch_};
  const ForOfEvaluationInput* iteration_input_;
  const ForOfEmissionView* iteration_view_;
  const ForInEmissionView* enumeration_;
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& evaluation_;
  SourceOperands source_operands_{graph_, evaluation_};
  FunctionOwnerId owner_;
  ExpressionConstants constants_;

  ExpressionForest forest_;
  std::optional<ClassKeyOperands> class_keys_;
  // The immutable evaluation plan outlives this builder. No pointers escape.
  std::pmr::vector<const ObjectInit*> objects_{&scratch_};
  const ObjectInit* ObjectAt(analysis::OpId op) const {
    return objects_.empty() ? nullptr : objects_[op.value];
  }
  std::size_t built_functions_ = 0;
  std::pmr::vector<std::size_t> object_sites_{&scratch_};
  std::span<const ModuleSymbol> modules_;
  std::pmr::vector<std::size_t> module_order_{&scratch_};
  std::size_t next_module_ = 0;
  RecoveryMode recovery_;
  std::span<const std::u16string> names_;
  std::pmr::vector<std::optional<std::size_t>> selection_indices_{&scratch_};
  std::pmr::vector<std::optional<std::size_t>> selection_bundles_{&scratch_};
  std::pmr::vector<std::size_t> selection_tasks_{&scratch_};
  std::span<const SelectionRegion> logicals_;
  std::pmr::vector<std::uint8_t> selection_built_{&scratch_};
  std::span<const BranchPolarity> polarity_;
  CallableKind callable_;
  analysis::ArithmeticSemantics arithmetic_;
};
std::variant<ExpressionForest, ExpressionFailure> BuildForest(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    std::uint32_t parameter_count, FunctionOwnerId owner,
    ExpressionConstants constants, std::span<const ModuleSymbol> modules,
    EvaluationFlow flow, RecoveryMode recovery, std::span<const std::u16string> names, std::span<const SelectionRegion> logicals, std::span<const BranchPolarity> polarity,
    CallableKind callable, analysis::ArithmeticSemantics arithmetic, ParameterForm parameters, const ForInEmissionView* enumeration, const ForOfEvaluationInput* iteration, const ForOfEmissionView* iteration_view,
    const ExceptionResultStages* stages = nullptr, analysis::WorkBlockId entry = {}, std::vector<ExprId>* assignments = nullptr) {
  auto bindings = flow == EvaluationFlow::kNormal ? BuildBindingPlan(graph, evaluation, parameter_count, parameters, enumeration, iteration)
      : BuildPhasedBindingPlan(graph, evaluation, parameter_count, parameters, enumeration, iteration,
          iteration_view ? &iteration_view->exit_copies : nullptr);
  if (const auto* error = std::get_if<BindingError>(&bindings)) {
    if (*error == BindingError::kResourceLimit) return Error::kResourceLimit;
    if (*error == BindingError::kWorkLimit) return Error::kWorkLimit;
    return Error::kBinding;
  }
  try {
    return ForestBuilder(graph, evaluation, owner, constants,
                         std::get<BindingPlan>(std::move(bindings)), modules, recovery, names, logicals, polarity, callable, arithmetic, enumeration, iteration_view, iteration, stages, entry, assignments).Build();
  } catch (TreeStructureError error) {
    if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
    if (error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
    return Error::kOwnership;
  } catch (Error error) { return error;
  } catch (const ExpressionFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<ExpressionForest, ExpressionFailure> BuildExpressionForest(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    std::uint32_t parameter_count, FunctionOwnerId owner, ExpressionConstants constants, std::span<const ModuleSymbol> modules, RecoveryMode recovery,
    std::span<const std::u16string> names, std::span<const SelectionRegion> logicals, std::span<const BranchPolarity> polarity, CallableKind callable, analysis::ArithmeticSemantics arithmetic, ParameterForm parameters, const ForInEmissionView* enumeration, const ForOfEvaluationInput* iteration, const ForOfEmissionView* iteration_view) {
  return BuildForest(graph, evaluation, parameter_count, owner, constants, modules, EvaluationFlow::kNormal, recovery, names, logicals, polarity, callable, arithmetic, parameters, enumeration, iteration, iteration_view);
}
std::variant<ExpressionForest, ExpressionFailure> BuildPhasedExpressionForest(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    std::uint32_t parameter_count, FunctionOwnerId owner, ExpressionConstants constants, std::span<const ModuleSymbol> modules, RecoveryMode recovery,
    std::span<const std::u16string> names, std::span<const SelectionRegion> logicals, std::span<const BranchPolarity> polarity, CallableKind callable, analysis::ArithmeticSemantics arithmetic, ParameterForm parameters, const ForInEmissionView* enumeration, const ForOfEvaluationInput* iteration, const ForOfEmissionView* iteration_view) {
  return BuildForest(graph, evaluation, parameter_count, owner, constants, modules, EvaluationFlow::kPhased, recovery, names, logicals, polarity, callable, arithmetic, parameters, enumeration, iteration, iteration_view);
}
std::variant<ResultStagedExpressionForest, ExpressionFailure> BuildResultStagedExpressionForest(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const ExceptionResultStages& stages, analysis::WorkBlockId entry,
    std::uint32_t parameter_count, FunctionOwnerId owner, ExpressionConstants constants, std::span<const ModuleSymbol> modules, RecoveryMode recovery,
    std::span<const std::u16string> names, std::span<const SelectionRegion> logicals, std::span<const BranchPolarity> polarity, CallableKind callable, analysis::ArithmeticSemantics arithmetic, ParameterForm parameters, const ForInEmissionView* enumeration, const ForOfEvaluationInput* iteration, const ForOfEmissionView* iteration_view) {
  ResultStagedExpressionForest result;
  auto built = BuildForest(graph, evaluation, parameter_count, owner, constants, modules, EvaluationFlow::kPhased, recovery, names, logicals, polarity, callable, arithmetic, parameters, enumeration, iteration, iteration_view, &stages, entry, &result.assignments);
  if (const auto* failure = std::get_if<ExpressionFailure>(&built)) return *failure;
  result.forest = std::get<ExpressionForest>(std::move(built));
  return result;
}
}  // namespace abcd::source
