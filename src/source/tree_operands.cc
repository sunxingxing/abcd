// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_installation.h"
#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "lexical_super.h"
#include "call_plan.h"
#include "../analysis/value_edits.h"
#include "evaluation_liveness.h"
#include "../analysis/value_phi.h"
#include "iterator_continuation.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <type_traits>

#include "assignment_values.h"
#include "carried_declarations.h"
#include "carried_slot.h"
#include "receiver_cell.h"
#include "class_tree.h"
#include "class_initializer_file.h"
#include "capture_cells.h"
#include "class_key_operands.h"
#include "direct_class_key.h"
#include "class_inner_scope.h"
#include "derived_projection.h"
#include "derived_native_protocol.h"
#include "phased_derived_projection.h"
#include "phased_function_file.h"
#include "derived_value_states.h"
#include "environment_renewal_binding.h"
#include "expression_observation.h"
#include "function_object.h"
#include "implicit_constructor.h"
#include "integer_nan.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "named_tdz.h"
#include "native_arguments.h"
#include "original_flow.h"
#include "original_inputs.h"
#include "operand_literal.h"
#include "phase_evaluation.h"
#include "sendable_class.h"
#include "staged_literal_names.h"
#include "super_store.h"
#include "template_tree.h"
#include "tree_correspondence.h"
#include "object_property_constants.h"
#include "object_descriptor_file.h"

namespace abcd::source {
std::optional<TreeSemanticError> CheckTreeReceiverOperand(FunctionOwnerId owner, const TreeExpression& syntax) {
  const auto* receiver = std::get_if<ThisExpr>(&syntax);
  if (!receiver) return TreeSemanticError::kOperator;
  if (receiver->owner != owner) return TreeSemanticError::kOperand;
  return {};
}

std::optional<TreeSemanticError> CheckTreeEntryOperand(const FunctionTree& tree,
    const analysis::EntryDefinition& entry, analysis::ValueKinds domain, const TreeExpression& syntax) {
  using Error = TreeSemanticError;
  const auto symbol_is = [&](SymbolId expected) -> std::optional<Error> {
    const auto* symbol = std::get_if<SymbolExpr>(&syntax);
    if (!symbol) return Error::kOperator;
    if (symbol->symbol != expected) return Error::kOperand;
    return {};
  };
  if (const auto* parameter = std::get_if<analysis::ParameterEntry>(&entry)) {
    if (parameter->index >= tree.parameters.size()) return Error::kOperand;
    return symbol_is(tree.parameters[parameter->index].symbol);
  }
  if (std::holds_alternative<analysis::UndefinedLocalEntry>(entry)) {
    const auto* literal = std::get_if<TreeLiteral>(&syntax);
    if (!literal) return Error::kOperator;
    if (!domain.IsLanguage() || !std::holds_alternative<UndefinedLiteral>(*literal)) return Error::kOperand;
    return {};
  }
  if (std::holds_alternative<analysis::ReceiverEntry>(entry)) {
    if (tree.callable != CallableKind::kDerivedConstructor) return CheckTreeReceiverOperand(tree.owner, syntax);
    const auto* literal = std::get_if<TreeLiteral>(&syntax);
    if (!literal) return Error::kOperator;
    if (!std::holds_alternative<UndefinedLiteral>(*literal)) return Error::kOperand;
    return {};
  }
  if (std::holds_alternative<analysis::CallableEntry>(entry)) {
    if (!domain.IsLanguage() || !tree.self) return Error::kOperand;
    return symbol_is(*tree.self);
  }
  if (std::holds_alternative<analysis::NewTargetEntry>(entry)) {
    if (!NativeNewTarget(tree.identity.contract)) return Error::kNewTargetPremise;
    if (IsArrowCallable(tree.callable)) return Error::kNewTargetOwner;
    const auto* target = std::get_if<NewTargetExpr>(&syntax);
    if (!target) return Error::kOperator;
    if (target->owner != tree.owner || target->form != NewTargetForm::kAbiEntry) return Error::kNewTargetOwner;
    return {};
  }
  return Error::kOperand;
}

namespace {
using Error = TreeSemanticError;
// Native literal fields consume original uses. A CFG copy only reads a value
// that has already been produced, except for its separately proved phi input.
enum class InputPosition : std::uint8_t { kOperand, kInitializer, kEdgeCopy };
class OperandCheck {
 public:
  OperandCheck(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      const FunctionTree& tree, const TreeFlow& flow,
      ExpressionConstants constants, OriginalFlow& original,
      OriginalInputBuilder& inputs)
      : operand_scratch_(inputs.Scratch()), graph_(graph), evaluation_(evaluation), tree_(tree), flow_(flow),
        constants_(constants), original_(original), inputs_(inputs) {}
  void Run() {
    if (!evaluation_.class_projection.key_evaluations.empty()) class_keys_.emplace(graph_, evaluation_);
    VerifyObjectPropertyConstants(graph_, evaluation_, tree_, flow_, constants_);
    RequireMeaning(original_.environment_renewal == graph_.environment_renewal,
                   Error::kOperand);
    if (flow_.carried_declarations.empty()) VerifyRenewalBindings(tree_, original_);
    RequireMeaning(original_.guarded_catches == graph_.guarded_catches, Error::kOperand);
    RequireMeaning(constants_.operations.size() == graph_.ops.size() &&
                   constants_.name_count <= tree_.names.size() &&
                   constants_.text_count <= tree_.texts.size(), Error::kConstant);
    CheckPrivateClassInstallations();
    if (const auto* arrays = ArrayInitializations(evaluation_)) {
      // VerifyTreeFlow has checked this plan's array structure and ownership.
      // The operand phase independently verifies the pool facts it consumed.
      const auto checked = VerifyArrayInitializationMetadata(graph_, *arrays, tree_.identity.contract,
          constants_, tree_.names);
      if (const auto* error = std::get_if<ArrayInitializationError>(&checked)) {
        if (*error == ArrayInitializationError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ArrayInitializationError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kOperand;
      }
      for (const auto& step : arrays->steps) {
        if (step.kind == ArrayStepKind::kLength || step.kind == ArrayStepKind::kAdvance)
          original_.operations[step.operation.value].private_array_cursor = true;
      }
    }
    const auto super_rhs = SuperStoreRhsCandidates(tree_);
    const auto indexed = IndexCallArgumentUses(graph_, evaluation_);
    if (const auto* error = std::get_if<CallPlanError>(&indexed)) {
      if (*error == CallPlanError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == CallPlanError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kOperand;
    }
    const auto& uses = std::get<CallArgumentUses>(indexed);
    if (evaluation_.literals) RequireMeaning(CheckStagedLiteralNames(*evaluation_.literals, evaluation_.logical_objects, constants_, tree_.names), Error::kConstant);
    if (constants_.number_type_text)
      RequireMeaning(constants_.number_type_text->value < constants_.text_count &&
                     tree_.texts[constants_.number_type_text->value] == u"number", Error::kConstant);
    for (const auto& site : evaluation_.class_prototype_reads) {
      RequireMeaning(HasClassPrototypeKey(site, constants_, tree_.names, tree_.texts), Error::kConstant);
      RequireMeaning(site.creation.value < constants_.operations.size(), Error::kConstant);
      const auto* definition = std::get_if<std::shared_ptr<const ClassTree>>(&constants_.operations[site.creation.value]);
      RequireMeaning(definition && *definition && (*definition)->operation == site.creation, Error::kConstant);
    }
    for (const auto read : evaluation_.class_projection.prototypes) {
      RequireMeaning(read.value < constants_.operations.size(), Error::kConstant);
      const auto site = std::lower_bound(evaluation_.class_prototype_reads.begin(), evaluation_.class_prototype_reads.end(), read,
          [&](const auto& entry, auto id) { return entry.read < id; });
      if (site != evaluation_.class_prototype_reads.end() && site->read == read) continue;
      const auto* name = std::get_if<NameId>(&constants_.operations[read.value]);
      RequireMeaning(name && name->value < tree_.names.size() && tree_.names[name->value] == u"prototype", Error::kConstant);
    }
    for (const auto& call : evaluation_.class_initializers) {
      RequireMeaning(call.creation.value < constants_.operations.size(), Error::kConstant);
      const auto* definition = std::get_if<std::shared_ptr<const ClassTree>>(&constants_.operations[call.creation.value]);
      RequireMeaning(definition && *definition && (*definition)->initializer_site &&
          *(*definition)->initializer_site == call, Error::kConstant);
      // A layout carries the original call, never a fabricated initializer
      // body. Final record verification repeats this check after preparation.
      if (!(*definition)->constructor) {
        RequireMeaning(!(*definition)->initializer, Error::kConstant);
        continue;
      }
      RequireMeaning((*definition)->initializer && (*definition)->initializer->call == call, Error::kConstant);
      const auto& fields = *(*definition)->initializer;
      const auto* site = fields.context.CreationSite();
      RequireMeaning(MatchesInitializerCreation(graph_, call.method, tree_.method, site) &&
          fields.Tree().identity == tree_.identity && fields.Tree().method == site->target,
          Error::kConstant);
    }
    if (!evaluation_.class_projection.owners.empty()) {
      for (const auto& exit : graph_.exceptional_exits) {
        const auto member = exit.op.value;
        const auto owner = evaluation_.class_projection.owners[member];
        if (!owner) continue;
        RequireMeaning(evaluation_.operations[member].kind == EvaluationKind::kMemberProjection &&
            owner->value < flow_.expressions.size() && flow_.expressions[owner->value], Error::kOperand);
        const auto expression = *flow_.expressions[owner->value];
        const auto* klass = std::get_if<ClassExpr>(&tree_.expressions[expression.value].expression);
        RequireMeaning(klass && klass->definition && klass->definition->operation == *owner, Error::kOperand);
        original_.operations[member].evidence.Edit().class_member_owner = owner;
      }
    }
    for (const auto& definition_site : evaluation_.class_definitions) {
      RequireMeaning(definition_site.creation.value < constants_.operations.size(), Error::kConstant);
      const auto* definition = std::get_if<std::shared_ptr<const ClassTree>>(&constants_.operations[definition_site.creation.value]);
      RequireMeaning(definition && *definition, Error::kConstant);
      const auto& members = (*definition)->definitions;
      const auto found = std::lower_bound(members.begin(), members.end(), definition_site.order,
          [&](const auto& member, auto position) { return member.site.order < position; });
      RequireMeaning(found != members.end() && found->site == definition_site, Error::kConstant);
      const auto check = [&](const ClassDefinedMember* site, const RouteInputIdentity& identity,
          analysis::OpId method_id, abc::ClassMethodKind kind) {
        RequireMeaning(method_id.value < graph_.ops.size(), Error::kConstant);
        const auto& operation = graph_.ops[method_id.value];
        RequireMeaning(operation.origin.value < graph_.origins.size(), Error::kConstant);
        const auto* method = std::get_if<analysis::ValueFunctionCreation>(&operation.operation);
        const auto* key = std::get_if<ComputedMemberKey>(&definition_site.key);
        // ResolveDefinedMember indexes the file occurrence before phase cleanup.
        const auto& origin = graph_.origins[operation.origin.value];
        RequireMeaning(site && method && identity == tree_.identity &&
            site->function.creator == tree_.method && site->AtOperation(definition_site.definition) && site->kind == kind &&
            site->computed_key == (key ? std::optional{key->use} : std::nullopt) &&
            site->function.pc == origin.original.value_or(origin.pc) &&
            site->function.creation.method == method->method, Error::kConstant);
      };
      const auto methods = definition_site.Methods();
      for (std::size_t i = 0; i < methods.size(); ++i) {
        const auto& omitted = found->omissions[i];
        RequireMeaning(!(found->bodies[i] && omitted), Error::kConstant);
        RequireMeaning((*definition)->constructor ?
            (found->bodies[i].has_value() || omitted.has_value()) == methods[i].operation.has_value() :
            !found->bodies[i] && !omitted, Error::kConstant);
        if (found->bodies[i]) check(found->bodies[i]->DefinedMemberCreation(), found->bodies[i]->Identity(),
            *methods[i].operation, methods[i].kind);
        if (omitted) {
          // Recheck the original definition occurrence even for a marked gap.
          // Its context grants no internal body/closure/ABI proof.
          RequireMeaning(omitted->InputGap(), Error::kConstant);
          check(omitted->context.DefinedMember(), omitted->context.Identity(), *methods[i].operation, methods[i].kind);
        }
      }
    }
    functions_seen_.resize(evaluation_.functions.size());
    function_children_.resize(evaluation_.functions.size());
    for (std::size_t i = 0; i < evaluation_.functions.size(); ++i) {
      function_children_[i] = {evaluation_.functions[i].child, i};
    }
    std::sort(function_children_.begin(), function_children_.end(), [&](const auto& a, const auto& b) {
      return a.first < b.first;
    });
    for (std::size_t i = 1; i < function_children_.size(); ++i) {
      RequireMeaning(function_children_[i - 1].first != function_children_[i].first, Error::kOperand);
    }
    for (const auto& site : evaluation_.object_definitions) {
      for (const auto& member : site.Methods()) {
        if (!member.operation) continue;
        const auto id = *member.operation;
        RequireMeaning(id.value < flow_.expressions.size() && flow_.expressions[id.value], Error::kOperand);
        const auto expression = *flow_.expressions[id.value];
        ConsumeFunction(id, analysis::kNoLiteralProperty, expression);
        original_.operations[id.value].intrinsic_expression = expression;
        original_.operations[id.value].result_expression = expression;
      }
    }
    std::size_t next_module = 0;
    std::size_t next_capture = evaluation_.modules.size();
    if(!evaluation_.modules.empty() || !evaluation_.guarded_reads.empty()) {
      original_.action_regions.resize(evaluation_.modules.size() + evaluation_.guarded_reads.size());
      original_.action_region_members.resize(graph_.ops.size());
    }
    std::pmr::vector<std::optional<std::size_t>> module_aliases{&operand_scratch_};
    if (!tree_.modules.empty()) {
      module_aliases.resize(tree_.symbols.size());
      for (std::size_t i = 0; i < tree_.modules.size(); ++i) {
        const auto symbol = tree_.modules[i].symbol;
        RequireMeaning(symbol.value < module_aliases.size() && !module_aliases[symbol.value], Error::kOperand);
        module_aliases[symbol.value] = i;
      }
    }
    RequireMeaning(tree_.ImplicitConstructor() == (constants_.implicit_constructor != nullptr), Error::kOperand);
    if (constants_.implicit_constructor) {
      RequireMeaning(tree_.callable == CallableKind::kDerivedConstructor &&
          &constants_.implicit_constructor->values.graph == &graph_ &&
          tree_.identity == constants_.implicit_constructor->input.Identity() &&
          tree_.method == constants_.implicit_constructor->input.Method(), Error::kOperand);
      const auto proof = ProveImplicitConstructor(*constants_.implicit_constructor);
      RequireMeaning(std::holds_alternative<ImplicitConstructorProof>(proof), Error::kOperand);
    }
    if (tree_.parameter_form == ParameterForm::kInvocationRest && graph_.phases.empty()) {
      RequireMeaning(constants_.derived_constructor && constants_.invocation_owner &&
          &constants_.derived_constructor->values.graph == &graph_ &&
          tree_.identity == constants_.derived_constructor->input.Identity() &&
          tree_.method == constants_.derived_constructor->input.Method(), Error::kOperand);
      // Recompute from the immutable original frame and current working graph;
      // a synthetic parameter or a cached projection is never proof authority.
      const auto checked = ProjectDerivedConstructor(*constants_.derived_constructor,
          *constants_.invocation_owner, constants_.forwarding_captures);
      if (const auto* error = std::get_if<DerivedProjectionError>(&checked)) {
        if (*error == DerivedProjectionError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == DerivedProjectionError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kOperand;
      }
      const auto& proof = std::get<DerivedProjection>(checked);
      RequireMeaning(proof.form == DerivedConstructorForm::kInvocationRest &&
          proof.guards == tree_.receiver_guards, Error::kOperand);
    }
    if (tree_.derived_protocol && graph_.phases.empty()) {
      RequireMeaning(
          constants_.derived_protocol &&
              *tree_.derived_protocol == *constants_.derived_protocol &&
              constants_.derived_constructor && constants_.invocation_owner,
          Error::kOperand);
      auto checked = ProjectDerivedConstructor(
          *constants_.derived_constructor, *constants_.invocation_owner, constants_.forwarding_captures, constants_.derived_defaults);
      if (const auto* error = std::get_if<DerivedProjectionError>(&checked)) {
        if (*error == DerivedProjectionError::kResourceLimit)
          throw Error::kResourceLimit;
        if (*error == DerivedProjectionError::kWorkLimit)
          throw Error::kWorkLimit;
        throw Error::kOperand;
      }
      const auto& proof = std::get<DerivedProjection>(checked);
      RequireMeaning(proof.native == tree_.derived_protocol &&
                         proof.guards == tree_.receiver_guards,
                     Error::kOperand);
    }
    const auto* phased_derived = constants_.phased_derived;
    const auto* phase = constants_.class_creator.Phase();
    if (!graph_.phases.empty() && !tree_.receiver_guards.empty())
      RequireMeaning(phase && &phase->Phases().Graph() == &graph_ &&
          tree_.identity == phase->Phases().Identity() && tree_.method == phase->Phases().Target(),
          Error::kOperand);
    if (!graph_.phases.empty() && tree_.callable == CallableKind::kDerivedConstructor) {
      RequireMeaning(phase && phased_derived && phased_derived->Matches(*phase, graph_) &&
          tree_.identity == phase->Phases().Identity() && tree_.method == phase->Phases().Target() &&
          (tree_.parameter_form == ParameterForm::kInvocationRest) ==
              (phased_derived->Form() == DerivedConstructorForm::kInvocationRest) &&
          std::ranges::equal(phased_derived->Guards(), tree_.receiver_guards) &&
          constants_.derived_protocol == phased_derived->Native() &&
          tree_.derived_protocol.has_value() == (phased_derived->Native() != nullptr) &&
          (!tree_.derived_protocol || *tree_.derived_protocol == *phased_derived->Native()), Error::kOperand);
      super_receivers_ = phased_derived->PropertyReceivers();
    } else RequireMeaning(!phased_derived, Error::kOperand);
    if (const auto* receivers = constants_.derived_property_receivers) {
      const auto* function = constants_.derived_constructor;
      RequireMeaning(graph_.phases.empty() && tree_.callable == CallableKind::kDerivedConstructor &&
          function && receivers->Matches(*function, graph_) &&
          tree_.identity == function->input.Identity() && tree_.method == function->input.Method(), Error::kOperand);
      super_receivers_ = receivers->Uses();
    }
    const auto receiver_count = super_receivers_.size();
    original_.super_receivers.reserve(receiver_count);
    std::optional<DerivedValueStates> derived_states;
    for (std::size_t i = 0; !phased_derived && i < graph_.ops.size(); ++i) {
      if (graph_.ops[i].life != analysis::ValueLife::kLive ||
          evaluation_.operations[i].kind == EvaluationKind::kMemberProjection ||
          !analysis::IsValueOperation<analysis::ValueSuperSpread>(graph_.ops[i].operation)) continue;
      RequireMeaning(constants_.derived_constructor &&
          &constants_.derived_constructor->values.graph == &graph_ &&
          tree_.identity == constants_.derived_constructor->input.Identity() &&
          tree_.method == constants_.derived_constructor->input.Method(), Error::kOperand);
      auto states = BuildDerivedValueStates(*constants_.derived_constructor,
          analysis::OpId{static_cast<std::uint32_t>(i)}, {});
      if (const auto* error = std::get_if<DerivedProjectionError>(&states)) {
        if (*error == DerivedProjectionError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == DerivedProjectionError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kOperand;
      }
      derived_states.emplace(std::get<DerivedValueStates>(std::move(states)));
      break; // One shared identity index for every original super occurrence.
    }
    if(original_.iterations)for(std::uint32_t l=0;l<original_.iterations->loops.size();++l) {
      const auto& native=*original_.iterations;
      current_=native.loops[l].acquisition;origin_={graph_.ops[current_.value].origin.value};
      const auto& syntax=std::get<ForOfStmt>(tree_.statements[native.statements[l].value].statement);
      InputAt(0,syntax.iterable);
    }
    for (const auto& native : original_.enumerations) {
      current_ = native.original.acquisition.operation;
      origin_ = {graph_.ops[current_.value].origin.value};
      const auto& syntax = std::get<ForInStmt>(tree_.statements[native.statement.value].statement);
      RequireMeaning(syntax.object == native.object && syntax.key == native.key, Error::kOperand);
      InputAt(0, syntax.object);
    }
    RequireMeaning(tree_.receiver_guards == evaluation_.receiver_guards, Error::kOperand);
    RequireMeaning(tree_.receiver_guards.size() == constants_.receiver_guards.size() &&
        std::equal(tree_.receiver_guards.begin(), tree_.receiver_guards.end(), constants_.receiver_guards.begin()), Error::kOperand);
    if (tree_.derived_protocol) {
      for (const auto call : tree_.derived_protocol->calls) {
        RequireMeaning(flow_.expressions[call.value].has_value(),
                       Error::kOperand);
        original_.operations[call.value].evidence.Edit().derived_construction =
            *flow_.expressions[call.value];
      }
      original_.derived_bindings.resize(tree_.derived_protocol->bindings.size());
      for (std::uint32_t b = 0; b < tree_.derived_protocol->bindings.size();
           ++b) {
        const auto binding = tree_.derived_protocol->bindings[b];
        RequireMeaning(
            flow_.expressions[binding.construction.value].has_value(),
            Error::kOperand);
        original_.derived_bindings[b] =
            *flow_.expressions[binding.construction.value];
        auto& range = original_.operations[binding.guard.value].evidence.Edit().derived_binding;
        if (!range) range = OriginalDerivedBindingRange{b, 0};
        ++range->count;
      }
    }
    VerifyMemberUpdates(graph_, evaluation_);
    RetainTemplateInputs(graph_,evaluation_,tree_,constants_,original_);
    original_.member_updates.reserve(MemberUpdates(evaluation_).updates.size());
    std::size_t numeric_count = 0;
    std::size_t unobserved_stores = 0;
    std::size_t installations = 0;
    for (std::size_t i = 0; i < evaluation_.operations.size(); ++i) {
      const auto kind = evaluation_.operations[i].kind;
      numeric_count += kind == EvaluationKind::kPostfixUpdate;
      unobserved_stores += kind == EvaluationKind::kElidedPure &&
          analysis::IsValueOperation<analysis::ValueLexicalStore>(graph_.ops[i].operation);
    }
    if (unobserved_stores) {
      RequireMeaning(original_.cells.has_value(), Error::kOperand);
      auto& stores = original_.cells->unobserved_stores;
      stores.reserve(unobserved_stores);
    }
    original_.numeric_updates.reserve(numeric_count);
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      if (evaluation_.operations[i].kind == EvaluationKind::kElidedPure &&
          analysis::IsValueOperation<analysis::ValueLexicalStore>(op.operation)) {
        original_.cells->unobserved_stores.push_back({static_cast<std::uint32_t>(i)});
        continue;
      }
      if (MemberUpdateIntrinsic(evaluation_, {static_cast<std::uint32_t>(i)})) continue;
      if (original_.iterations && original_.iterations->operations[i]) continue;
      if ((!original_.enumeration_operations.empty() && original_.enumeration_operations[i]) ||
          (!original_.forwarded_operations.empty() && original_.forwarded_operations[i])) continue;
      // Projected object accessors have no literal write of their own, but
      // their computed key still consumes the descriptor's original key use.
      if (evaluation_.operations[i].kind == EvaluationKind::kMemberProjection &&
          analysis::IsValueOperation<analysis::ValueDefineAccessor>(op.operation)) {
        current_ = {static_cast<std::uint32_t>(i)};
        if (const auto initializer = flow_.Initializer(current_)) {
          const auto& property = tree_.properties[initializer->value];
          if (property.computed_key) {
            RequireMeaning(property.kind == ObjectPropertyKind::kGetter ||
                property.kind == ObjectPropertyKind::kSetter, Error::kOperator);
            origin_ = {op.origin.value};
            const auto previous = input_position_;
            input_position_ = InputPosition::kInitializer;
            InputAt(1, *property.computed_key);
            input_position_ = previous;
          }
        }
        continue;
      }
      if (evaluation_.operations[i].kind == EvaluationKind::kModulePrologue ||
          evaluation_.operations[i].kind == EvaluationKind::kTemplateConstruction || evaluation_.operations[i].kind == EvaluationKind::kArrayCursor ||
          (evaluation_.operations[i].kind == EvaluationKind::kMemberProjection &&
           !IsProjectedComputedObjectMethod(graph_, EvaluationMemberOwners(evaluation_), i)) ||
          IsAbsentHeritageTransport(graph_, evaluation_, op) || op.life != analysis::ValueLife::kLive ||
          evaluation_.operations[i].kind == EvaluationKind::kElidedPure || evaluation_.operations[i].kind == EvaluationKind::kPostfixUpdate || evaluation_.operations[i].kind == EvaluationKind::kCellUpdate ||
          evaluation_.operations[i].kind == EvaluationKind::kAlias) continue;
      current_ = {static_cast<std::uint32_t>(i)};
      origin_ = {op.origin.value};
      if (analysis::IsValueOperation<analysis::ValueConcurrentNotification>(op.operation)) {
        RequireMeaning(tree_.concurrent.has_value() && evaluation_.concurrent &&
            evaluation_.concurrent->members[i] && !flow_.expressions[i],Error::kOperand);
        continue; // Payload identity is independently coupled to the return port.
      }
      if (analysis::IsValueOperation<analysis::ValueJump>(op.operation) || IsEnvironmentState(op.operation)) continue;
      if (analysis::IsValueOperation<analysis::ValueDebugger>(op.operation)) {
        RequireMeaning(!op.result && op.use_count == 0 && !flow_.expressions[i], Error::kOperand);
        continue;
      }
      if (evaluation_.operations[i].kind == EvaluationKind::kCellGuard) {
        RequireMeaning(evaluation_.cells && IsInitializedCellGuard(graph_, *evaluation_.cells, current_) &&
            !flow_.expressions[i], Error::kOperand);
        const auto value=*InitializedCellGuardInput(graph_,*evaluation_.cells,current_);
        const auto load=std::get<analysis::OpResult>(graph_.values[value.value].origin).op;
        if (CarriedAt(load)) {
          // An incoming language premise admits native bindings. A wrapper
          // must retain the raw guard unless this body proved a concrete store.
          RequireMeaning(std::holds_alternative<StoredInitialization>(
              evaluation_.cells->initialization.reads[load.value]), Error::kOperand);
        }
        original_.operations[i].evidence.Edit().initialized_guard=OriginalInitializedGuard{load,value};
        if (const auto* access = CarriedAt(current_)) {
          RequireMeaning(access->kind == CarriedAccessKind::kGuard && access->load == load,
              Error::kOperand);
          if (evaluation_.operations[load.value].kind != EvaluationKind::kElidedPure) {
            RequireMeaning(flow_.expressions[load.value].has_value(), Error::kOperand);
            RetainCarried(current_, OriginalCarriedAccessKind::kGuard, access->cell,
                *flow_.expressions[load.value], load);
          }
        }
        continue;
      }
      if (IsReceiverGuard(tree_, current_)) {
        if (tree_.callable != CallableKind::kDerivedConstructor) {
          const auto input = InitializedReceiverCheckInput(graph_, current_);
          RequireMeaning(input.has_value(), Error::kOperand);
          const auto& definition = graph_.values[input->value];
          const auto* result = std::get_if<analysis::OpResult>(&definition.origin);
          RequireMeaning(IsInitializedGuardInput(tree_.callable, graph_, *input) ||
              (result && result->op.value < graph_.ops.size() &&
               graph_.ops[result->op.value].life == analysis::ValueLife::kLive &&
               graph_.ops[result->op.value].result == input &&
               analysis::IsValueOperation<analysis::ValueLexicalLoad>(graph_.ops[result->op.value].operation)),
              Error::kOperand);
        }
        const auto* check = std::get_if<analysis::ValueSuperCheck>(&op.operation);
        RequireMeaning(check &&
            (tree_.callable == CallableKind::kDerivedConstructor ||
            check->kind == analysis::SuperCheckKind::kRequireInitialized) &&
            !op.result &&
            !flow_.expressions[i], Error::kOperand);
        original_.operations[i].initialized_receiver_check =
            check->kind == analysis::SuperCheckKind::kRequireInitialized;
        continue;
      }
      RequireMeaning(flow_.expressions[i].has_value(), Error::kOperand);
      const auto predicate = !flow_.branch_predicates.empty() ? flow_.branch_predicates[i] : std::nullopt;
      const auto expression = predicate.value_or(*flow_.expressions[i]);
      const MemberMutationProof* proof = MemberUpdateAt(evaluation_, current_);
      if (const auto* arrays = ArrayInitializations(evaluation_)) {
        if (const auto* mutation = arrays->Mutation(current_)) {
          RequireMeaning(!proof, Error::kOperand);
          if (mutation->write != current_) continue;
          proof = mutation;
        }
      }
      if (proof) {
        const auto& native=Node<MemberMutationExpr>(expression);
        RequireMeaning(tree_.strictness==Strictness::kStrict && ((std::get_if<MemberIncrement>(&native.operation) &&
              std::get_if<MemberIncrement>(&proof->operation) &&
              std::get<MemberIncrement>(native.operation)==std::get<MemberIncrement>(proof->operation)) ||
             (std::get_if<MemberCompound>(&native.operation) &&
              std::get_if<analysis::BinaryOperator>(&proof->operation) &&
              std::get<MemberCompound>(native.operation).operation==std::get<analysis::BinaryOperator>(proof->operation))) &&
            std::holds_alternative<MemberCompound>(native.operation)==bool(proof->rhs), Error::kOperator);
        current_=proof->read; origin_={graph_.ops[current_.value].origin.value};
        InputAt(0,native.target.base);
        if (proof->key) {
          const auto* key=std::get_if<ComputedKey>(&native.target.key);
          RequireMeaning(key,Error::kOperand);InputAt(1,key->expression);
        } else {
          Named(native.target.key,constants_.operations[proof->read.value]);
          Named(native.target.key,constants_.operations[proof->write.value]);
        }
        if (proof->rhs) {
          current_=proof->calculation;origin_={graph_.ops[current_.value].origin.value};
          InputAt(1,std::get<MemberCompound>(native.operation).rhs);
        }
        for(const auto& port:proof->ports) {
          RequireMeaning(flow_.expressions[port.operation.value]==expression,Error::kOperand);
          original_.operations[port.operation.value].completion=OriginalCompletionBoundary::kIntrinsicAction;
          if(graph_.ops[port.operation.value].result==proof->value)
            original_.operations[port.operation.value].result_expression=expression;
        }
        original_.member_updates.push_back({expression,*proof,native});
        continue;
      }
      if (!flow_.selection_truths.empty() && flow_.selection_truths[i]) {
        const auto& truth = *flow_.selection_truths[i];
        const auto& logical = Node<LogicalExpr>(expression);
        RequireMeaning(i < flow_.logical_operations.size() && flow_.logical_operations[i] &&
            logical.operation == *flow_.logical_operations[i], Error::kOperand);
        // Fresh flow proved the original pure truth equations and polarity,
        // not merely an operator shape. Check the retained input identity at
        // its original saving use; phi-edge inputs are verified below, and
        // ordered prefixes were consumed by flow. Those semantic obligations,
        // not an additional producer-kind list, authorize this projection.
        origin_ = {graph_.ops[truth.input_owner.value].origin.value};
        Input(truth.value, truth.input, truth.occurrence);
        original_.operations[i].control=OriginalControlInput{truth.input,
            logical.operation==TreeLogical::kNullish?OriginalControlKind::kNullishSelection:OriginalControlKind::kTruthSelection,truth.test};
        continue;
      }
      if (!predicate && !flow_.conditional_operations.empty() && flow_.conditional_operations[i]) {
        const auto& conditional = Node<ConditionalExpr>(expression);
        RequireMeaning(analysis::IsValueOperation<analysis::ValueBranch>(op.operation) && op.use_count == 1, Error::kOperand);
        auto condition = conditional.condition;
        // TreeFlow has checked each ordered prefix against its original
        // operation. The branch's SSA use corresponds to the Boolean after
        // those effects, rather than the enclosing sequence expression.
        while (tree_.expressions[condition.value].origin == origin_) {
          const auto* prefix = std::get_if<SequenceExpr>(&tree_.expressions[condition.value].expression);
          if (!prefix) break;
          condition = prefix->right;
        }
        Input(graph_.uses[op.first_use.value].operand, condition, op.first_use);
        // The verified conditional uses this exact Boolean input. Retain the
        // pinned predicate polarity through the common truth adapter; an input
        // occurrence alone cannot certify its raw taken/fallthrough phases.
        const auto truth=PureBranchTruth(graph_,current_);
        RequireMeaning(truth.has_value(),Error::kOperator);
        original_.operations[i].control=OriginalControlInput{condition,OriginalControlKind::kPredicate,truth};
        continue;
      }
      if (IsArrayInitialization(evaluation_, current_)) {
        const auto& element = Node<ArrayElement>(expression);
        const bool spread = analysis::IsValueOperation<analysis::ValueArraySpread>(op.operation);
        if (element.spread_start) {
          const analysis::UseId index{op.first_use.value + 1};
          RequireMeaning(spread && op.use_count == 3 && graph_.uses[index.value].role == analysis::OperandRole::kIndex, Error::kOperand);
          Input(graph_.uses[index.value].operand, *element.spread_start, index);
        }
        const auto value = spread ? std::get<ArraySpreadElement>(element.element).iterable :
            std::get<ArrayValueElement>(element.element).value;
        const auto role = spread ? analysis::OperandRole::kSource : analysis::OperandRole::kStoredValue;
        bool found = false;
        for (std::uint32_t u = 0; u < op.use_count; ++u) {
          const analysis::UseId use{op.first_use.value + u};
          if (graph_.uses[use.value].role == role) {
            RequireMeaning(!found, Error::kOperand); found = true;
            Input(graph_.uses[use.value].operand, value, use);
          }
        }
        RequireMeaning(found, Error::kOperand);
        original_.operations[i].intrinsic_expression = expression;
        original_.operations[i].completion = OriginalCompletionBoundary::kIntrinsicAction;
        continue;
      }
      if (const auto* array = ArrayLiteralFor(evaluation_, current_)) {
        const auto& syntax = Node<ArrayExpr>(expression);
        RequireMeaning(syntax.buffered == array->buffered, Error::kConstant);
        if (array->buffered) {
          const auto* buffer = std::get_if<AggregateConstant>(&constants_.operations[i]);
          RequireMeaning(buffer && buffer->count == array->buffered, Error::kConstant);
          for (std::uint32_t p = 0; p < array->buffered; ++p) {
            const auto& element = Node<ArrayElement>(tree_.arguments[syntax.elements.first + p]);
            BufferedLiteral(constants_.properties[buffer->first + p].value,
                std::get<ArrayValueElement>(element.element).value);
          }
        }
        original_.operations[i].intrinsic_expression = expression;
        original_.operations[i].result_expression = expression;
        original_.operations[i].completion = OriginalCompletionBoundary::kIntrinsicAction;
        continue;
      }
      if (PrivateLiteralStep(graph_, evaluation_, current_)) {
        const auto& assignment = Node<AssignmentExpr>(expression);
        const auto* target = std::get_if<SymbolTarget>(&assignment.target);
        const auto& object = Node<ObjectExpr>(assignment.value);
        const auto range = object.properties;
        RequireMeaning(target && assignment.lookup == analysis::PropertyLookup::kObject &&
            ObjectSpreads(tree_.identity.contract) && object.kind == AggregateKind::kObject &&
            !object.buffered && !object.elisions && range.count == 2 &&
            range.first < tree_.properties.size() && tree_.properties.size() - range.first >= 2, Error::kOperand);
        const auto& prefix = tree_.properties[range.first];
        const auto& field = tree_.properties[range.first + 1];
        const auto* copy = std::get_if<analysis::ValueCopyProperties>(&op.operation);
        const auto effect = copy && copy->kind == analysis::ObjectMutationKind::kSetPrototype
            ? ObjectPropertyEffect::kSetPrototype : ObjectPropertyEffect::kDefine;
        for (auto* item : {&prefix, &field})
          RequireMeaning(item->kind == ObjectPropertyKind::kData && !item->elisions_before &&
              item->name_setting == analysis::PropertyNameSetting::kNone &&
              item->effect == (item == &field ? effect : ObjectPropertyEffect::kDefine) && item->origin.value == op.origin.value, Error::kOperator);
        RequireMeaning(!prefix.key && !prefix.computed_key &&
            prefix.key_coercion == PropertyKeyCoercion::kBeforeValue &&
            Node<SymbolExpr>(prefix.value).symbol == target->symbol, Error::kOperand);
        InputAt(0, prefix.value);
        const auto computed = analysis::IsValueOperation<analysis::ValueComputedOwnWrite>(op.operation);
        const auto named = analysis::IsValueOperation<analysis::ValueOwnWrite>(op.operation);
        RequireMeaning(field.computed_key.has_value() == computed && field.key.has_value() == named &&
            field.key_coercion == (HasLateComputedKey(&*evaluation_.literals, current_)
                ? PropertyKeyCoercion::kPortableAfterValue : PropertyKeyCoercion::kBeforeValue), Error::kOperator);
        if (named) {
          const auto* name = std::get_if<NameId>(&constants_.operations[i]);
          RequireMeaning(name && *name == *field.key, Error::kConstant);
        }
        if (computed) InputAt(1, *field.computed_key);
        InputAt(computed ? 2 : 1, field.value);
        original_.operations[i].intrinsic_expression = expression;
        continue;
      }
      const auto input = [&](std::uint32_t ordinal) -> const analysis::ValueOperand& {
        return graph_.uses[op.first_use.value + ordinal].operand;
      };
      if (const auto kind = DynamicInstallation(graph_, op); kind != MemberInstallation::kNone) {
        ++installations;
        const auto& assignment = Node<AssignmentExpr>(expression);
        const auto* target = std::get_if<MemberTarget>(&assignment.target);
        RequireMeaning(tree_.identity.contract == SourceContract::kLanguageSourceV10 &&
            assignment.installation == kind && target && assignment.lookup == analysis::PropertyLookup::kObject,
            Error::kOperator);
        original_.operations[i].intrinsic_expression = expression;
        InputAt(0, target->base);
        if (kind == MemberInstallation::kMethod) {
          const auto* name = std::get_if<NameId>(&constants_.operations[i]);
          const auto* key = std::get_if<NameId>(&target->key);
          RequireMeaning(name && key && *name == *key, Error::kConstant);
          InputAt(1, assignment.value);
        } else {
          const auto* key = std::get_if<ComputedKey>(&target->key);
          RequireMeaning(key != nullptr, Error::kOperator);
          InputAt(1, key->expression);
          InputAt(kind == MemberInstallation::kSetter ? 3 : 2, assignment.value);
        }
        continue;
      }
      std::visit([&](const auto& operation) {
        using T = std::decay_t<decltype(operation)>;
        // Verified input reads own native evaluation boundaries. The common
        // projection withdraws them when replaced; ABI/host identity premises
        // and provenance remain independent. Rest allocation instead belongs
        // to invocation binding, never to a later SymbolExpr read.
        if constexpr (std::is_same_v<T, analysis::ValueFrameFunction>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(op.result && op.result->value < graph_.values.size() &&
              graph_.values[op.result->value].domain.IsLanguage() && tree_.self &&
              Node<SymbolExpr>(expression).symbol == tree_.self, Error::kOperand);
        } else if constexpr (std::is_same_v<T, analysis::SendableClassLoad>) {
          const auto symbol = Node<SymbolExpr>(expression).symbol;
          RequireMeaning(tree_.class_scope && tree_.class_scope->Sendable() &&
              tree_.class_scope == constants_.sendable_class_scope && tree_.class_inner &&
              symbol.value < tree_.symbols.size() &&
              tree_.symbols[symbol.value].kind == BindingKind::kClassInner, Error::kOperand);
          original_.operations[i].intrinsic_expression = expression;
        } else if constexpr (std::is_same_v<T, analysis::ValueGlobalObject>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(op.use_count == 0 && op.result && op.result->value < graph_.values.size() &&
              graph_.values[op.result->value].domain.IsLanguage(), Error::kOperand);
          (void)Node<RealmObjectExpr>(expression);
        } else if constexpr (std::is_same_v<T, analysis::ValueSymbolConstructor>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(op.use_count == 0 && op.result && op.result->value < graph_.values.size() &&
              graph_.values[op.result->value].domain.IsLanguage(), Error::kOperand);
          (void)Node<SymbolConstructorExpr>(expression);
        } else if constexpr (std::is_same_v<T, analysis::ValueRestArguments>) {
          original_.operations[i].evidence.Edit().invocation_parameter=ParameterId{operation.first_argument};
          original_.operations[i].completion=OriginalCompletionBoundary::kInvocationBinding;
          RequireMeaning(op.use_count == 0 && op.result && op.result->value < graph_.values.size() &&
              graph_.values[op.result->value].domain.IsLanguage() &&
              operation.first_argument < tree_.parameters.size() &&
              tree_.parameters[operation.first_argument].rest &&
              Node<SymbolExpr>(expression).symbol == tree_.parameters[operation.first_argument].symbol, Error::kOperand);
        } else if constexpr (std::is_same_v<T, analysis::ValueArgumentSnapshot>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& snapshot = Node<ArgumentSnapshotExpr>(expression);
          RequireMeaning(graph_.arguments && evaluation_.arguments == graph_.arguments &&
              snapshot.owner == tree_.owner && operation.slots == graph_.arguments->frame.parameters,
              Error::kOperand);
          if (snapshot.form == ArgumentSnapshotForm::kNativeEntry) {
            RequireMeaning(NativeArguments(tree_.identity.contract) && tree_.strictness == Strictness::kStrict,
                Error::kOperand);
            const auto result = ProveNativeArguments(graph_, tree_.callable, evaluation_.cells ? &evaluation_.cells->cells : nullptr,
                tree_.identity.contract);
            const auto* proof = std::get_if<NativeArgumentsProof>(&result);
            RequireMeaning(proof && proof->snapshot == current_, Error::kOperand);
            VerifyNativeArgumentsNames(tree_);
          }
          Arguments(op, snapshot.slots, 0, operation.slots);
        } else if constexpr (std::is_same_v<T, analysis::ValueThisProperty>) {
          RequireMeaning(!IsArrowCallable(tree_.callable)&&tree_.callable!=CallableKind::kDerivedConstructor,Error::kThisPropertyScope);
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(operation.kind <= analysis::ThisPropertyKind::kWriteValue, Error::kOperator);
          const bool write=analysis::WritesThisProperty(operation.kind);
          RequireMeaning(operation.name.has_value()==analysis::NamedThisProperty(operation.kind),Error::kOperator);
          ExprId base;const MemberKey* key;
          if(write){const auto& assigned=Node<AssignmentExpr>(expression);const auto* target=std::get_if<MemberTarget>(&assigned.target);RequireMeaning(target,Error::kOperator);base=target->base;key=&target->key;RequireMeaning(tree_.strictness==Strictness::kStrict,Error::kUnsupportedOperation);InputAt(operation.name?0:1,assigned.value);}
          else {const auto& member=Node<MemberExpr>(expression);RequireMeaning(member.lookup==analysis::PropertyLookup::kObject,Error::kOperator);base=member.base;key=&member.key;}
          RequireMeaning(Node<ThisExpr>(base).owner==tree_.owner,Error::kSuperReceiver);
          if(operation.name)Named(*key,constants_.operations[i]);
          else {
            const auto* computed=std::get_if<ComputedKey>(key);
            RequireMeaning(computed,Error::kOperator);
            InputAt(0,computed->expression);
            // RuntimeLd/StObjByValue (runtime_stubs-inl.h:640,664) checks
            // receiver coercibility before ToPropertyKey, at Get/PutValue.
            // Native MemberTarget retains the same reference through RHS;
            // common recovery owns these separate key/Get/Set events.
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueDynamicImport>) {
          RequireMeaning(DynamicImports(tree_.identity.contract), Error::kUnsupportedOperation);
          InputAt(0, Node<DynamicImportExpr>(expression).specifier);
          // Import has its own action and exception destination, including
          // when an enclosing await separately owns suspension and resumption.
          original_.operations[i].intrinsic_expression=expression;
        } else if constexpr (std::is_same_v<T, analysis::ValueArrayPattern>) {
          const auto& pattern=Node<ArrayPatternExpr>(expression);
          original_.has_array_patterns = true;
          // Each native pattern step has its own throwing action. Handler
          // snapshots also need this port outside an enclosing iterator.
          original_.operations[i].intrinsic_expression = expression;
          original_.operations[i].completion = OriginalCompletionBoundary::kIntrinsicAction;
          RequireMeaning(ArrayPatternAcquisition(tree_.identity.contract) && pattern.action==operation.action, Error::kUnsupportedOperation);
          RequireMeaning(pattern.fallback.has_value() == operation.fallback.has_value(), Error::kConstant);
          if (operation.fallback) {
            const auto* text = std::get_if<TextId>(&constants_.operations[i]);
            RequireMeaning(!text || text->value < constants_.text_count, Error::kConstant);
            const auto expected = PatternDefaultLiteral(*operation.fallback, text ? std::optional{*text} : std::nullopt);
            RequireMeaning(expected && pattern.fallback == expected, Error::kConstant);
          }
          InputAt(0, pattern.operand);
        } else if constexpr (std::is_same_v<T, analysis::ValueNewTarget>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(NativeNewTarget(tree_.identity.contract), Error::kNewTargetPremise);
          RequireMeaning(!IsArrowCallable(tree_.callable) && Node<NewTargetExpr>(expression).owner == tree_.owner &&
              Node<NewTargetExpr>(expression).form == NewTargetForm::kInstruction, Error::kNewTargetOwner);
        } else if constexpr (std::is_same_v<T, analysis::ValueFrameThis>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(op.result && op.result->value < graph_.values.size() &&
              graph_.values[op.result->value].domain.IsLanguage(), Error::kOperand);
          RequireMeaning(Node<ThisExpr>(expression).owner == tree_.owner, Error::kOperand);
        } else if constexpr (std::is_same_v<T, analysis::ValueCopy>) {
          if (!evaluation_.integer_nans.empty() && evaluation_.integer_nans[current_.value] == NaNProjection::kIntegerCoercion)
            IntegerInput(input(0), expression, op.first_use);
          else InputAt(0, expression);
        } else if constexpr (std::is_same_v<T, analysis::ValueObjectRest>) {
          RequireMeaning(ObjectRests(tree_.identity.contract),Error::kUnsupportedOperation);
          const auto& rest=Node<ObjectRestExpr>(expression);
          RequireMeaning(rest.keys.count==operation.keys,Error::kOperand);
          original_.operations[i].intrinsic_expression=expression;
          InputAt(0,rest.source);
          for(std::uint32_t k=0;k<operation.keys;++k){InputAt(k+1,tree_.arguments[rest.keys.first+k]);}
        } else if constexpr (std::is_same_v<T, analysis::ValueThrow>) {
          if(analysis::ThrowsIntrinsicTypeError(operation.kind)){Node<PatternFailureExpr>(expression);original_.operations[i].intrinsic_expression=expression;}
          else if (operation.kind == analysis::ThrowKind::kNamedTdz) {
            RequireMeaning(operation.tdz_name && !VerifyNamedTdzExpression(
                graph_, current_, constants_, tree_, expression, *operation.tdz_name), Error::kConstant);
            original_.operations[i].intrinsic_expression = expression;
          }
          else InputAt(0,expression);
        } else if constexpr (std::is_same_v<T, analysis::ValueSuperCheck>) {
          const bool lexical = std::binary_search(constants_.lexical_receiver_checks.begin(),
              constants_.lexical_receiver_checks.end(), current_);
          RequireMeaning(operation.kind == analysis::SuperCheckKind::kRequireInitialized &&
              Node<ThisExpr>(expression).owner == tree_.owner, Error::kOperand);
          if (lexical) {
            const auto value = InitializedReceiverCheckInput(graph_, current_);
            const auto load = value ? CapturedReceiverLoad(graph_, *value) : std::nullopt;
            RequireMeaning(IsArrowCallable(tree_.callable) && load && evaluation_.cells,
                Error::kOperand);
            const auto& cells = evaluation_.cells->cells;
            const auto cell = cells.operations[load->value];
            RequireMeaning(cell && std::holds_alternative<IncomingCell>(cells.cells[cell->value].storage),
                Error::kOperand);
          } else {
            RequireMeaning(tree_.derived_protocol &&
                std::binary_search(tree_.derived_protocol->reads.begin(),
                    tree_.derived_protocol->reads.end(), current_), Error::kOperand);
          }
          original_.operations[i].intrinsic_expression = expression;
        } else if constexpr (std::is_same_v<T, analysis::ValueReturn>) {
          InputAt(0, expression);
          if (tree_.derived_protocol) {
            RequireMeaning(std::binary_search(
                               tree_.derived_protocol->returns.begin(),
                               tree_.derived_protocol->returns.end(), current_),
                           Error::kOperand);
            if (!tree_.derived_protocol->implicit_returns.empty() &&
                std::ranges::binary_search(tree_.derived_protocol->implicit_returns, current_)) {
              // A join can preserve the receiver in a private binding. The
              // source omits this leaf, so it must own no evaluating subtree.
              const auto& leaf = tree_.expressions[expression.value].expression;
              const auto* receiver = std::get_if<ThisExpr>(&leaf);
              RequireMeaning((receiver && receiver->owner == tree_.owner) ||
                  std::holds_alternative<SymbolExpr>(leaf), Error::kOperand);
            }
            original_.operations[i].derived_return = true;
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueUnary>) {
          if(operation.op==analysis::UnaryOperator::kTemplateObject){
            const auto* site=TemplateSite(evaluation_,current_);RequireMeaning(site,Error::kOperand);const auto& object=Node<TemplateObjectExpr>(expression);RequireMeaning(object.quasis&&object.quasis->size()==site->quasis.size(),Error::kConstant);
            for(std::size_t q=0;q<site->quasis.size();++q){const auto& expected=site->quasis[q];const auto* raw=std::get_if<TextId>(&constants_.operations[expected.raw.value]);RequireMeaning(raw&&(*object.quasis)[q].raw==*raw,Error::kConstant);const auto* cooked=expected.cooked?std::get_if<TextId>(&constants_.operations[expected.cooked->value]):nullptr;RequireMeaning((*object.quasis)[q].cooked==(cooked?std::optional{*cooked}:std::nullopt),Error::kConstant);}
            original_.operations[i].intrinsic_expression=expression;
          } else original_.operations[i].intrinsic_expression=Unary(operation.op, input(0), expression);
        } else if constexpr (std::is_same_v<T, analysis::ValueAwait>) {
          InputAt(0, Node<AwaitExpr>(expression).operand);
          original_.operations[i].intrinsic_expression=expression;
        } else if constexpr (std::is_same_v<T, analysis::ValueYield>) {
          const auto& yielded = Node<YieldExpr>(expression);
          const auto& origin = operation.origin.Get();
          RequireMeaning((yielded.form == YieldForm::kDirect && origin.form == analysis::YieldForm::kDirect) ||
              (yielded.form == YieldForm::kDelegate && origin.form == analysis::YieldForm::kDelegate), Error::kOperator);
          if (origin.return_iterator) {
            RequireMeaning(static_cast<bool>(evaluation_.for_of), Error::kOperator);
            const auto& routes = evaluation_.for_of->delegate_returns;
            const auto found = std::ranges::lower_bound(routes, current_,
                [&](auto a, auto b) { return a < b; }, &ForOfDelegateReturn::yield);
            RequireMeaning(found != routes.end() && found->yield == current_, Error::kOperator);
          }
          if (tree_.callable == CallableKind::kAsyncGenerator) {
            const bool suspension_proved = yielded.form == YieldForm::kDelegate
                ? origin.private_registers &&
                  std::holds_alternative<analysis::DelegateErasedDefinitions>(*origin.private_registers)
                : origin.awaited_rejections.has_value();
            RequireMeaning(origin.execution == analysis::YieldExecution::kAsynchronous &&
                suspension_proved, Error::kOperator);
          }
          InputAt(0, yielded.operand);
          original_.operations[i].intrinsic_expression=expression;
        } else if constexpr (std::is_same_v<T, analysis::ValueBranch>) {
          if (flow_.branch_polarity[current_.value] == BranchPolarity::kFallthrough) {
            using U = analysis::UnaryOperator;
            if (BooleanEvaluation(graph_, input(0))) {
              RequireMeaning(operation.predicate == U::kFalseOrZero || operation.predicate == U::kTrueOrNonzeroNumber, Error::kOperator);
              Unary(operation.predicate == U::kFalseOrZero ? U::kTrueOrNonzeroNumber : U::kFalseOrZero, input(0), expression);
            } else Unary(operation.predicate, input(0), UnaryInput(expression, TreeUnary::kNot));
          } else Unary(operation.predicate, input(0), expression);
          original_.operations[i].control=OriginalControlInput{expression,OriginalControlKind::kPredicate,
              PureTruthTest{TruthDomains::All(),flow_.branch_polarity[current_.value]==BranchPolarity::kTaken?
                  TruthDomains::Truthy():TruthDomains::Truthy().Complement(),PureTruthOutcome::kDecision}};
        } else if constexpr (std::is_same_v<T, analysis::ValueBinary>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& binary = Node<BinaryExpr>(expression);
          RequireMeaning(binary.operation == HoleSourceOperator(evaluation_.holes ? &*evaluation_.holes : nullptr,
              current_, operation.op), Error::kOperator);
          if (IntegerCoercion(op.operation)) {
            IntegerInput(input(0), binary.left, analysis::UseId{op.first_use.value});
            IntegerInput(input(1), binary.right, analysis::UseId{op.first_use.value + 1});
          } else {
            Input(input(0), binary.left, analysis::UseId{op.first_use.value});
            Input(input(1), binary.right, analysis::UseId{op.first_use.value + 1});
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueHole>) {
          RequireMeaning(evaluation_.holes && tree_.hole && Node<SymbolExpr>(expression).symbol == *tree_.hole,
              Error::kOperand);
        } else if constexpr (std::is_same_v<T, analysis::ValueModuleRead>) {
          RequireMeaning(next_module < evaluation_.modules.size(), Error::kOperand);
          const OriginalActionRegionId region{static_cast<std::uint32_t>(next_module)};
          const auto& module = evaluation_.modules[next_module++];
          const auto& reference = Node<SymbolExpr>(expression);
          RequireMeaning(reference.loading == operation.loading && reference.domain == operation.domain &&
              reference.approximate_import == module.pair.approximate, Error::kOperand);
          const auto symbol = reference.symbol;
          RequireMeaning(module.pair.read == current_ && module.read == operation &&
              symbol.value < module_aliases.size() && module_aliases[symbol.value] &&
              tree_.modules[*module_aliases[symbol.value]].target == module.target, Error::kOperand);
          // ModuleGuards and TreeFlow already proved this composition, including
          // order, no bypass and exception ownership. Export the whole native
          // GetValue, never a no-throw cap for its raw pre-guard load.
          const auto exit=module.pair.guard.value_or(current_);
          RequireMeaning(exit.value<graph_.ops.size()&&flow_.expressions[exit.value]==expression,Error::kOperand);
          original_.action_regions[region.value]={expression,current_,exit,current_,symbol,{}};
          for(const auto member:{current_,exit}) {
            auto& owner=original_.action_region_members[member.value];
            RequireMeaning(!owner||owner==region,Error::kOperand);owner=region;
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueModuleWrite>) {
          const auto* binding = std::get_if<ModuleStoreConstant>(&constants_.operations[i]);
          RequireMeaning(binding && binding->slot == operation.slot, Error::kConstant);
          SymbolId symbol;
          if (binding->initialize) {
            RequireMeaning(flow_.statements[i].has_value(), Error::kOperand);
            const auto* declaration = std::get_if<DeclarationStmt>(&tree_.statements[flow_.statements[i]->value].statement);
            RequireMeaning(declaration && declaration->initializer == expression, Error::kOperand);
            symbol = declaration->symbol;
            InputAt(0, expression);
            Store(*flow_.statements[i],symbol,expression,input(0));
          } else {
            const auto& assignment = Node<AssignmentExpr>(expression);
            const auto* target = std::get_if<SymbolTarget>(&assignment.target);
            RequireMeaning(target != nullptr, Error::kOperand);
            symbol = target->symbol;
            InputAt(0, assignment.value);
            Store(expression,symbol,assignment.value,input(0));
          }
          RequireMeaning(symbol.value < module_aliases.size() && module_aliases[symbol.value], Error::kOperand);
          const auto& alias = tree_.modules[*module_aliases[symbol.value]];
          RequireMeaning(alias.target == binding->target && alias.access == ModuleAccess::kMutable &&
              (!binding->initialize || alias.local), Error::kOperand);
        } else if constexpr (std::is_same_v<T, analysis::ValueGuard>) {
          // Flow independently proved this placement is the checked read's
          // same expression; combined-origin checking covers both original PCs.
          RequireMeaning((evaluation_.operations[i].kind == EvaluationKind::kModuleGuard ||
              evaluation_.operations[i].kind == EvaluationKind::kGuardedCellRead), Error::kUnsupportedOperation);
          if (const auto* access = CarriedAt(current_))
            RequireMeaning(access->kind == CarriedAccessKind::kGuard && access->load &&
                GuardedPeer(evaluation_, current_) == access->load &&
                flow_.expressions[access->load->value] == expression, Error::kOperand);
        } else if constexpr (std::is_same_v<T, analysis::SendableLoad>) {
          if (InitializerReceiverLoad(constants_.invocation_owner, op)) {
            const auto& owner = *constants_.invocation_owner;
            RequireMeaning(owner.Target() == tree_.method && owner.Identity() == tree_.identity &&
                owner.Callable() == tree_.callable && op.result &&
                op.result->value < graph_.values.size() &&
                graph_.values[op.result->value].domain.IsLanguage() &&
                Node<ThisExpr>(expression).owner == tree_.owner &&
                GuardedInput(evaluation_, current_), Error::kOperand);
            const auto exit = *GuardedPeer(evaluation_, current_);
            RequireMeaning(next_capture < original_.action_regions.size() &&
                flow_.expressions[exit.value] == expression, Error::kOperand);
            const OriginalActionRegionId region{static_cast<std::uint32_t>(next_capture++)};
            original_.action_regions[region.value] = {
                expression, current_, exit, current_, {}, {}, OriginalReadKind::kInitializerReceiver};
            original_.action_region_members[i] = original_.action_region_members[exit.value] = region;
            original_.operations[exit.value].initialized_receiver_check = true;
            return;
          }
          const auto* binding = std::get_if<SendableModuleReadConstant>(&constants_.operations[i]);
          RequireMeaning(binding && !operation.address.depth.value && binding->slot.value == operation.address.slot.value &&
              binding->domain == tree_.module_domain, Error::kOperand);
          const auto& reference = Node<SymbolExpr>(expression);
          const auto symbol = reference.symbol;
          RequireMeaning(reference.loading == analysis::ModuleLoading::kOrdinary && reference.domain == binding->domain &&
              symbol.value < module_aliases.size() && module_aliases[symbol.value], Error::kOperand);
          const auto& alias = tree_.modules[*module_aliases[symbol.value]];
          RequireMeaning(alias.target == binding->target && !alias.local &&
              (alias.access == ModuleAccess::kReadOnly || evaluation_.class_projection.sendable_allocation),
              Error::kOperand);
          if (binding->form == SendableModuleReadConstant::Form::kInitialized) {
            const auto* phase = constants_.class_creator.Phase();
            const analysis::InstructionId site{graph_.origins[op.origin.value].site.value};
            RequireMeaning(phase && &phase->Phases().Graph() == &graph_ &&
                std::ranges::binary_search(phase->Phases().InitializedSendableLoads(), site) &&
                !GuardedInput(evaluation_, current_) && op.result &&
                graph_.values[op.result->value].domain.IsLanguage(), Error::kOperand);
            original_.operations[i].intrinsic_expression = expression;
            return;
          }
          RequireMeaning(GuardedInput(evaluation_, current_), Error::kOperand);
          const auto exit = *GuardedPeer(evaluation_, current_);
          const auto* name = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&constants_.operations[exit.value]);
          RequireMeaning(name && *name && (*name)->spelling &&
              tree_.symbols[symbol.value].name.value < tree_.names.size() &&
              next_capture < original_.action_regions.size() && flow_.expressions[exit.value] == expression, Error::kOperand);
          const auto& spelling = tree_.names[tree_.symbols[symbol.value].name.value];
          RequireMeaning(spelling == *(*name)->spelling, Error::kOperand);
          // Read and guard own one native GetValue. Its abrupt completion
          // belongs to the original guard, including a user catch if present.
          const OriginalActionRegionId region{static_cast<std::uint32_t>(next_capture++)};
          original_.action_regions[region.value] = {expression,current_,exit,current_,symbol,{},OriginalReadKind::kModule};
          original_.action_region_members[i] = original_.action_region_members[exit.value] = region;
        } else if constexpr (std::is_same_v<T, analysis::SendableStore>) {
          const auto* binding = std::get_if<SendableModuleStoreConstant>(&constants_.operations[i]);
          if (binding && binding->form == SendableModuleStoreConstant::Form::kClassAssignment) {
            const auto& classes = evaluation_.class_projection;
            RequireMeaning(classes.sendable_allocation && !operation.address.depth.value &&
                binding->slot == operation.address.slot, Error::kOperand);
            const auto& assignment = Node<AssignmentExpr>(expression);
            const auto* target = std::get_if<SymbolTarget>(&assignment.target);
            RequireMeaning(target && target->symbol.value < module_aliases.size() &&
                module_aliases[target->symbol.value], Error::kOperand);
            const auto& alias = tree_.modules[*module_aliases[target->symbol.value]];
            RequireMeaning(alias.target == binding->target && !alias.local && alias.access == ModuleAccess::kMutable,
                Error::kOperand);
            InputAt(0, assignment.value);
            Store(expression, target->symbol, assignment.value, input(0));
            return;
          }
          const auto& storage = evaluation_.sendable_function_storage;
          RequireMeaning(binding && storage && storage == constants_.sendable_function_storage &&
              !operation.address.depth.value && binding->slot == operation.address.slot &&
              flow_.statements[i] && binding->creation.value < flow_.expressions.size() &&
              flow_.expressions[binding->creation.value] == expression &&
              std::holds_alternative<FunctionExpr>(tree_.expressions[expression.value].expression), Error::kOperand);
          const auto found = std::ranges::lower_bound(storage->stores, binding->slot.value, {}, [](const auto& store) {
            return store.slot.value;
          });
          RequireMeaning(found != storage->stores.end() && found->slot == binding->slot &&
              found->store == current_ && found->creation == binding->creation, Error::kOperand);
          const auto* declaration = std::get_if<DeclarationStmt>(&tree_.statements[flow_.statements[i]->value].statement);
          RequireMeaning(declaration && declaration->initializer == expression &&
              declaration->form == DeclarationForm::kSendableFunction, Error::kOperand);
          const auto symbol = declaration->symbol;
          RequireMeaning(symbol.value < module_aliases.size() && module_aliases[symbol.value], Error::kOperand);
          const auto& alias = tree_.modules[*module_aliases[symbol.value]];
          RequireMeaning(alias.target == binding->target && alias.local && alias.access == ModuleAccess::kMutable,
              Error::kOperand);
          InputAt(0, expression);
          Store(*flow_.statements[i], symbol, expression, input(0));
        } else if constexpr (std::is_same_v<T, analysis::ValueLexicalLoad>) {
          if (CarriedOperand(expression, next_capture)) return;
          if (ReceiverCellLoad(graph_, evaluation_, tree_.callable, analysis::OpId{static_cast<std::uint32_t>(i)})) {
            RequireMeaning(std::holds_alternative<ThisExpr>(tree_.expressions[expression.value].expression) &&
                std::get<ThisExpr>(tree_.expressions[expression.value].expression).owner == tree_.owner, Error::kOperand);
            original_.operations[i].intrinsic_expression=expression;
            return;
          }
          const auto symbol = CellSymbol(expression,CellAccessKind::kLoad);
          RequireMeaning(Node<SymbolExpr>(expression).symbol == symbol, Error::kOperand);
          if (GuardedInput(evaluation_, current_)) {
            const auto exit = *GuardedPeer(evaluation_, current_);
            RequireMeaning(next_capture < original_.action_regions.size() && flow_.expressions[exit.value] == expression, Error::kOperand);
            const OriginalActionRegionId region{static_cast<std::uint32_t>(next_capture++)};
            original_.action_regions[region.value] = {expression,current_,exit,current_,symbol,{},OriginalReadKind::kCapture};
            original_.action_region_members[i] = original_.action_region_members[exit.value] = region;
          } else {
            original_.operations[i].intrinsic_expression = expression;
            original_.operations[i].initialized_capture_read = InitializedCaptureRead();
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueLexicalStore>) {
          if (CarriedOperand(expression, next_capture)) return;
          if (const auto cell = DeferredCell()) {
            // Deferred TDZ initialization: the cell's own declaration statement
            // owns the stored value, exactly as a module initialization does.
            RequireMeaning(flow_.statements[i].has_value() && cell->value < flow_.cells.size() &&
                flow_.cells[cell->value] && original_.cells && cell->value < original_.cells->bindings.size(), Error::kOperand);
            const auto* declaration = std::get_if<DeclarationStmt>(&tree_.statements[flow_.statements[i]->value].statement);
            RequireMeaning(declaration && declaration->initializer == expression &&
                declaration->symbol == *flow_.cells[cell->value] &&
                original_.cells->bindings[cell->value].binding == declaration->symbol &&
                original_.cells->bindings[cell->value].declaration == flow_.statements[i], Error::kOperand);
            InputAt(0, expression);
            Store(*flow_.statements[i], declaration->symbol, expression, input(0));
            return;
          }
          const auto& assignment = Node<AssignmentExpr>(expression);
          const auto* target = std::get_if<SymbolTarget>(&assignment.target);
          RequireMeaning(target && target->symbol == CellSymbol(expression,CellAccessKind::kStore), Error::kOperand);
          InputAt(0, assignment.value);
          Store(expression,target->symbol,assignment.value,input(0));
        } else if constexpr (std::is_same_v<T, analysis::ValuePrivateField>) {
          // Reads, writes and brand checks can all enter IteratorClose.
          // Bind the original throw port to the private operation itself.
          original_.operations[i].intrinsic_expression = expression;
          if (operation.action == analysis::PrivateFieldAction::kDefine) {
            const auto& field = Node<FieldDefinitionExpr>(expression);
            RequireMeaning(IsReceiverField(graph_, op, evaluation_.aliases), Error::kOperand);
            const auto* key = std::get_if<analysis::PrivateFieldId>(&field.key);
            RequireMeaning(key && *key == operation.field, Error::kOperator);
            InputAt(0, field.receiver);
            InputAt(1, field.value);
            return;
          }
          const auto& access = Node<PrivateFieldExpr>(expression);
          RequireMeaning(access.field == operation.field && access.action == operation.action &&
              access.stored_value.has_value() == (operation.action == analysis::PrivateFieldAction::kWrite),
              Error::kOperator);
          InputAt(0,access.receiver);
          if (access.stored_value) InputAt(1,*access.stored_value);
        } else if constexpr (std::is_same_v<T, analysis::ValueNamedRead>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& member = Node<MemberExpr>(expression);
          Named(member.key, constants_.operations[i]);
          RequireMeaning(member.lookup == operation.lookup, Error::kOperator);
          RequireMeaning(operation.lookup == analysis::PropertyLookup::kSuper ||
              operation.lookup == analysis::PropertyLookup::kObject, Error::kOperator);
          PropertyReceiver(operation.lookup, expression, member.base);
        } else if constexpr (std::is_same_v<T, analysis::ValueNamedWrite>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& assigned = Node<AssignmentExpr>(expression);
          const auto* member = std::get_if<MemberTarget>(&assigned.target);
          RequireMeaning(member != nullptr, Error::kOperator);
          Named(member->key, constants_.operations[i]);
          RequireMeaning(assigned.lookup == operation.lookup, Error::kOperator);
          PropertyReceiver(operation.lookup, expression, member->base); InputAt(1, assigned.value);
          if (operation.lookup == analysis::PropertyLookup::kSuper &&
              !InitializedSuperThisStore(tree_, expression, original_))
            CheckSuperStore(assigned.value, super_rhs);
        } else if constexpr (std::is_same_v<T, analysis::ValuePropertyRead>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& member = Node<MemberExpr>(expression);
          RequireMeaning(member.lookup == operation.lookup, Error::kOperator);
          if (operation.lookup == analysis::PropertyLookup::kSuper) CheckSuperKey(input(1), expression);
          const auto* key = std::get_if<ComputedKey>(&member.key);
          RequireMeaning(key != nullptr, Error::kOperator);
          PropertyReceiver(operation.lookup, expression, member.base); InputAt(1, key->expression);
        } else if constexpr (std::is_same_v<T, analysis::ValuePropertyDelete>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(tree_.strictness==Strictness::kStrict,Error::kDeleteStrictness);
          const auto& node=Node<DeleteExpr>(expression);
          const auto* key=std::get_if<ComputedKey>(&node.key);
          RequireMeaning(key!=nullptr,Error::kOperator);
          InputAt(0,node.base);InputAt(1,key->expression);
        } else if constexpr (std::is_same_v<T, analysis::ValuePropertyWrite>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(tree_.strictness == Strictness::kStrict, Error::kUnsupportedOperation);
          const auto& assignment = Node<AssignmentExpr>(expression);
          const auto* member = std::get_if<MemberTarget>(&assignment.target);
          RequireMeaning(member != nullptr, Error::kOperator);
          const auto* key = std::get_if<ComputedKey>(&member->key);
          RequireMeaning(key != nullptr, Error::kOperator);
          RequireMeaning(assignment.lookup == operation.lookup, Error::kOperator);
          if (operation.lookup == analysis::PropertyLookup::kSuper) {
            CheckSuperStore(assignment.value, super_rhs);
            CheckSuperKey(input(1), expression);
          }
          PropertyReceiver(operation.lookup, expression, member->base); InputAt(1, key->expression);
          InputAt(2, assignment.value);
        } else if constexpr (std::is_same_v<T, analysis::ValueIndexedWrite>) {
          RequireMeaning(operation.kind==analysis::IndexedDefinition::kOwnStore || operation.kind==analysis::IndexedDefinition::kDefineField,Error::kOperator);
          const auto expected = std::to_string(operation.index);
          const std::u16string key(expected.begin(), expected.end());
          const auto matches = [&](std::optional<NameId> name) {
            return name && name->value < tree_.names.size() && tree_.names[name->value] == key;
          };
          const bool staged = IsStagedLiteral(
              evaluation_.literals ? &*evaluation_.literals : nullptr, current_);
          if (staged && evaluation_.operations[i].kind != EvaluationKind::kInitializer) {
            RequireMeaning(operation.kind == analysis::IndexedDefinition::kDefineField, Error::kOperator);
            const auto* name = std::get_if<NameId>(&constants_.operations[i]);
            RequireMeaning(name && matches(*name), Error::kConstant);
            StagedLiteralAssignment(expression, i);
            return;
          }
          const auto initializer = flow_.Initializer(current_);
          RequireMeaning(initializer.has_value(), Error::kOperand);
          const auto& property = tree_.properties[initializer->value];
          RequireMeaning(property.kind == ObjectPropertyKind::kData, Error::kOperator);
          original_.operations[i].evidence.Edit().intrinsic_property=initializer;
          RequireMeaning(matches(property.key), Error::kConstant);
          const auto previous = input_position_;
          input_position_ = staged ? InputPosition::kOperand : InputPosition::kInitializer;
          InputAt(1, property.value); input_position_ = previous;
        } else if constexpr (std::is_same_v<T, analysis::ValueCopyProperties>) {
          const auto initializer = flow_.Initializer(current_);
          RequireMeaning((operation.kind == analysis::ObjectMutationKind::kSetPrototype ||
              ObjectSpreads(tree_.identity.contract)) && initializer,Error::kUnsupportedOperation);
          const auto& property=tree_.properties[initializer->value];
          RequireMeaning(property.kind == ObjectPropertyKind::kData, Error::kOperator);
          RequireMeaning(!property.key && property.name_setting==analysis::PropertyNameSetting::kNone &&
              property.effect == (operation.kind == analysis::ObjectMutationKind::kSetPrototype ?
                  ObjectPropertyEffect::kSetPrototype : ObjectPropertyEffect::kDefine),Error::kOperator);
          const auto target=ResolveEvaluationOperand(evaluation_,input(0));
          const auto result=op.result?ResolveEvaluationOperand(evaluation_,analysis::ValueOperand{*op.result}):analysis::ValueOperand{analysis::SpecialValue::kUndefined};
          const auto* target_id=std::get_if<analysis::ValueId>(&target);
          const auto* result_id=std::get_if<analysis::ValueId>(&result);
          RequireMeaning(target_id && result_id && *target_id==*result_id,Error::kOperand);
          original_.operations[i].evidence.Edit().intrinsic_property=initializer;
          const auto previous = input_position_;
          input_position_ = InputPosition::kInitializer;
          InputAt(1, property.value);
          input_position_ = previous;
        } else if constexpr (std::is_same_v<T,
                                            analysis::ValueComputedOwnWrite>) {
          if (IsReceiverField(graph_, op, evaluation_.aliases)) {
            const auto& field = Node<FieldDefinitionExpr>(expression);
            const auto* key = std::get_if<ComputedKey>(&field.key);
            RequireMeaning(key != nullptr, Error::kOperator);
            original_.operations[i].intrinsic_expression = expression;
            InputAt(0, field.receiver);
            InputAt(1, key->expression);
            InputAt(2, field.value);
            return;
          }
          // Either the premise-gated name-setting store, or a plain
          // CreateDataProperty definition with operand order verified by the
          // literal plan. Check both original uses against their source nodes.
          const bool naming = operation.kind == analysis::OwnWriteKind::kStore &&
              operation.name_setting == analysis::PropertyNameSetting::kPropertyKey;
          const bool definition = (operation.kind == analysis::OwnWriteKind::kDefineField ||
              operation.kind == analysis::OwnWriteKind::kStore) &&
              operation.name_setting == analysis::PropertyNameSetting::kNone;
          const auto initializer = flow_.Initializer(current_);
          RequireMeaning((definition || (naming && ComputedFunctionNames(tree_.identity.contract))) &&
              initializer, Error::kUnsupportedOperation);
          const auto property_id = *initializer;
          const auto& property = tree_.properties[property_id.value];
          const bool method = IsProjectedComputedObjectMethod(graph_, EvaluationMemberOwners(evaluation_), i);
          RequireMeaning(property.kind == (method ? ObjectPropertyKind::kMethod : ObjectPropertyKind::kData), Error::kOperator);
          RequireMeaning(!property.key && property.computed_key && property.effect == ObjectPropertyEffect::kDefine &&
              property.name_setting == operation.name_setting, Error::kOperator);
          const bool late_key = HasLateComputedKey(evaluation_.literals ? &*evaluation_.literals : nullptr, current_);
          const bool native_key = IsModuleFamilyDestination(constants_.destination);
          const auto coercion = !late_key ? PropertyKeyCoercion::kBeforeValue :
              native_key ? PropertyKeyCoercion::kAfterValue : PropertyKeyCoercion::kPortableAfterValue;
          RequireMeaning(property.key_coercion == coercion &&
              (!late_key || (definition && (native_key || ObjectSpreads(tree_.identity.contract))) ||
               (naming && native_key && tree_.identity.contract == SourceContract::kLanguageSourceV10 &&
                property.value.value < tree_.expressions.size() &&
                std::holds_alternative<ClassExpr>(tree_.expressions[property.value.value].expression))),
              Error::kOperator);
          if (!method) original_.operations[i].evidence.Edit().intrinsic_property = property_id;
          const auto previous = input_position_;
          input_position_ = InputPosition::kInitializer;
          InputAt(1, *property.computed_key);
          if (!method) InputAt(2, property.value);
          input_position_ = previous;
        } else if constexpr (std::is_same_v<T, analysis::ValueOwnWrite>) {
          if (IsStagedLiteral(evaluation_.literals ? &*evaluation_.literals : nullptr, current_) &&
              evaluation_.operations[i].kind != EvaluationKind::kInitializer) {
            StagedLiteralAssignment(expression, i);
            return;
          }
          if (IsReceiverField(graph_, op, evaluation_.aliases)) {
            const auto& field = Node<FieldDefinitionExpr>(expression);
            original_.operations[i].intrinsic_expression=expression;
            const auto* name = std::get_if<NameId>(&constants_.operations[i]);
            const auto* key = std::get_if<NameId>(&field.key);
            RequireMeaning(name && key && *name == *key, Error::kConstant);
            InputAt(0, field.receiver); InputAt(1, field.value);
            return;
          }
          const auto initializer = flow_.Initializer(current_);
          RequireMeaning(initializer.has_value(), Error::kOperand);
          const auto& property = tree_.properties[initializer->value];
          RequireMeaning(property.kind == ObjectPropertyKind::kData, Error::kOperator);
          original_.operations[i].evidence.Edit().intrinsic_property=initializer;
          RequireMeaning(property.name_setting == operation.name_setting, Error::kOperator);
          const auto* name = std::get_if<NameId>(&constants_.operations[i]);
          RequireMeaning(name && name->value < constants_.name_count && property.key == *name, Error::kConstant);
          // LiteralPlan proved the receiver's allocation. Check the stored
          // value at its original use, including any save owned by that use.
          const auto previous = input_position_;
          input_position_ = IsStagedLiteral(
              evaluation_.literals ? &*evaluation_.literals : nullptr, current_)
              ? InputPosition::kOperand : InputPosition::kInitializer;
          InputAt(1, property.value);
          input_position_ = previous;
        } else if constexpr (std::is_same_v<T, analysis::ValueString>) {
          const auto* text = std::get_if<TextId>(&constants_.operations[i]);
          RequireMeaning(text && text->value < constants_.text_count, Error::kConstant);
          // Allocating literals own an action as well as a value. Keep its
          // Before/Commit available to protected-route replay.
          switch (operation.kind) {
            case analysis::PoolTextKind::kString:
              RequireMeaning(Literal<TextId>(expression) == *text, Error::kConstant);
              break;
            case analysis::PoolTextKind::kBigInt:
              RequireMeaning(Node<BigIntExpr>(expression).text == *text, Error::kConstant);
              original_.operations[i].intrinsic_expression = expression;
              break;
            case analysis::PoolTextKind::kRegExp: {
              const auto& literal = Node<RegExpExpr>(expression);
              RequireMeaning(literal.text == *text && literal.flags == operation.flags, Error::kConstant);
              original_.operations[i].intrinsic_expression = expression;
              break;
            }
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueGlobalRead>) {
          original_.operations[i].intrinsic_expression=expression;
          RequireMeaning(operation.lookup == analysis::GlobalLookup::kName || GlobalScripts(tree_.identity.contract), Error::kUnsupportedOperation);
          const auto* name = std::get_if<NameId>(&constants_.operations[i]);
          RequireMeaning(name && name->value < constants_.name_count &&
              Node<GlobalNameExpr>(expression).name == *name && !Node<GlobalNameExpr>(expression).value &&
              Node<GlobalNameExpr>(expression).operation == (operation.lookup == analysis::GlobalLookup::kName ? analysis::GlobalOp::kReadName : analysis::GlobalOp::kReadVar), Error::kConstant);
        } else if constexpr (std::is_same_v<T, analysis::ValueGlobalWrite>) {
          RequireMeaning(GlobalScripts(tree_.identity.contract), Error::kUnsupportedOperation);
          original_.operations[i].intrinsic_expression=expression;
          const auto& store=Node<GlobalNameExpr>(expression);
          const auto* name=std::get_if<NameId>(&constants_.operations[i]);
          RequireMeaning(name && *name==store.name && store.operation==operation.operation && store.value, Error::kConstant);
          InputAt(0,*store.value);
        } else if constexpr (std::is_same_v<T, analysis::ValueInvoke>) {
          RequireMeaning(operation.range_semantics == analysis::RangeCallSemantics::kCommon ||
              WideRangeCalls(tree_.identity.contract), Error::kUnsupportedOperation);
          original_.operations[i].intrinsic_expression=expression;
          constexpr std::uint32_t kValuePrefix = 1;
          constexpr std::uint32_t kMemberPrefix = 2;
          const auto verify_carrier = [&] {
            RequireMeaning(CallSpread(tree_.identity.contract) == CallSpreadSemantics::kPrivateArgumentsV1 &&
                op.use_count == kMemberPrefix + 1 && operation.arguments == 1, Error::kOperand);
            const auto source = ResolveEvaluationOperand(evaluation_, input(2));
            const auto* value = std::get_if<analysis::ValueId>(&source);
            RequireMeaning(value && value->value < graph_.values.size() && value->value < uses.values.size() &&
                uses.values[value->value] == 1, Error::kOperand);
            const auto* result = std::get_if<analysis::OpResult>(&graph_.values[value->value].origin);
            RequireMeaning(result && result->op.value < graph_.ops.size() &&
                analysis::IsValueOperation<analysis::ValueArrayAllocation>(graph_.ops[result->op.value].operation), Error::kOperand);
            const auto& placement = evaluation_.operations[result->op.value];
            RequireMeaning((placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kNestedLiteral) &&
                placement.consumer == analysis::UseId{op.first_use.value + 2}, Error::kOperand);
          };
          if (const auto* host = std::get_if<ExplicitReceiverCallExpr>(&tree_.expressions[expression.value].expression)) {
            RequireMeaning((host->surface == ReceiverCallSurface::kGroupedOptional ||
                constants_.host_operations.Contains(HostOperation::kCallReceiver)) &&
                operation.receiver == analysis::InvokeReceiver::kExplicit &&
                ((operation.form == analysis::CallArgumentForm::kApplyArray) ==
                 (host->surface == ReceiverCallSurface::kHostApply)) &&
                op.use_count >= kMemberPrefix && operation.arguments == op.use_count - kMemberPrefix, Error::kOperand);
            if (host->surface == ReceiverCallSurface::kHostApply) verify_carrier();
            InputAt(0, host->callee);
            InputAt(1, host->receiver);
            Arguments(op, host->arguments, kMemberPrefix, operation.arguments);
            return;
          }
          const auto& call = Node<CallExpr>(expression);
          InputAt(0, call.callee);
          if (operation.form == analysis::CallArgumentForm::kApplyArray) {
            verify_carrier();
            RequireMeaning(call.array_arguments && call.arguments.count == 0, Error::kOperand);
            if (call.reference == CallReference::kMember) Receiver(op, call, input(0), input(1));
            else if (call.reference == CallReference::kGuardedMember) GuardedReceiver(op, input(0), input(1));
            else RequireMeaning(HasUndefinedApplyReceiver(graph_, evaluation_, op), Error::kOperand);
            InputAt(2, *call.array_arguments);
            return;
          }
          RequireMeaning(!call.array_arguments, Error::kOperand);
          if (operation.receiver == analysis::InvokeReceiver::kExplicit) {
            RequireMeaning(call.reference == CallReference::kMember || call.reference == CallReference::kGuardedMember, Error::kOperand);
            if (call.reference == CallReference::kGuardedMember) GuardedReceiver(op, input(0), input(1));
            else Receiver(op, call, input(0), input(1));
            Arguments(op, call.arguments, kMemberPrefix, operation.arguments);
          } else {
            RequireMeaning(operation.receiver == analysis::InvokeReceiver::kUndefined &&
                call.reference == CallReference::kValue, Error::kOperand);
            Arguments(op, call.arguments, kValuePrefix, operation.arguments);
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueSuperCall>) {
          RequireMeaning(operation.callee == analysis::SuperCalleeSource::kInvocationFunction,
              Error::kUnsupportedOperation);
          RequireMeaning(tree_.callable == CallableKind::kDerivedConstructor, Error::kOperand);
          const auto& call = Node<SuperCallExpr>(expression);
          RequireMeaning(call.source == operation.source, Error::kOperand);
          if (operation.source == analysis::SuperArgumentSource::kInvocationFrame) {
            RequireMeaning(op.use_count == 1 && !operation.arguments, Error::kOperand);
            if (tree_.parameter_form == ParameterForm::kInvocationRest) {
              const auto* spread = std::get_if<SpreadArguments>(&call.arguments);
              RequireMeaning(spread && tree_.parameters.size() == 1 &&
                  Node<SymbolExpr>(spread->iterable).symbol == tree_.parameters.front().symbol &&
                  (!phased_derived || std::ranges::binary_search(phased_derived->Calls(), current_)), Error::kOperand);
            } else RequireMeaning(tree_.ImplicitConstructor() && std::holds_alternative<ArgumentRange>(call.arguments) &&
                !std::get<ArgumentRange>(call.arguments).count, Error::kOperand);
          } else {
            const auto* range = std::get_if<ArgumentRange>(&call.arguments);
            RequireMeaning(range, Error::kOperand);
            Arguments(op, *range, 0, operation.arguments);
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueSuperSpread>) {
          RequireMeaning(tree_.callable == CallableKind::kDerivedConstructor &&
              op.use_count == 2 && op.result, Error::kOperand);
          const auto& call = Node<SuperCallExpr>(expression);
          RequireMeaning(call.source == analysis::SuperArgumentSource::kExplicit, Error::kOperand);
          const auto* spread = std::get_if<SpreadArguments>(&call.arguments);
          RequireMeaning(spread, Error::kOperand);
          const auto* constructor = std::get_if<analysis::ValueId>(&input(0));
          RequireMeaning(phased_derived ?
              std::ranges::binary_search(phased_derived->Calls(), current_) :
              (derived_states && constructor && constructor->value < derived_states->values.size() &&
               derived_states->values[constructor->value] == DerivedValueState::kConstructor), Error::kOperand);
          InputAt(1, spread->iterable);
        } else if constexpr (std::is_same_v<T, analysis::ValueConstruct>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& construct = Node<ConstructExpr>(expression);
          InputAt(0, construct.constructor);
          constexpr std::uint32_t kConstructorPrefix = 1;
          const auto* arguments = std::get_if<ArgumentRange>(&construct.arguments);
          RequireMeaning(arguments, Error::kOperand);
          Arguments(op, *arguments, kConstructorPrefix, operation.arguments);
        } else if constexpr (std::is_same_v<T, analysis::ValueConstructApply>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& construct = Node<ConstructExpr>(expression);
          RequireMeaning(op.use_count == 2, Error::kOperand);
          const auto* array_arguments = std::get_if<ArrayArguments>(&construct.arguments);
          const bool hosted = array_arguments && array_arguments->form == ArrayArgumentForm::kHostConstructApply;
          const bool ark_spread = array_arguments && array_arguments->form == ArrayArgumentForm::kArkConstructSpread;
          const bool projected = array_arguments && array_arguments->form == ArrayArgumentForm::kCommonJsConstructSpread;
          if (hosted) {
            RequireMeaning(constants_.host_operations.Contains(HostOperation::kConstructApply), Error::kOperand);
          } else if (!ark_spread && !projected) {
            const auto callee = ResolveEvaluationOperand(evaluation_, input(0));
            const auto* callee_value = std::get_if<analysis::ValueId>(&callee);
            RequireMeaning(callee_value && callee_value->value < graph_.values.size(), Error::kOperand);
            const auto* constructor = std::get_if<analysis::OpResult>(&graph_.values[callee_value->value].origin);
            RequireMeaning(constructor && constructor->op.value < graph_.ops.size() &&
                DirectFunctionObject(graph_.ops[constructor->op.value].operation).has_value(), Error::kOperand);
          }
          const auto source = ResolveEvaluationOperand(evaluation_, input(1));
          const auto* value = std::get_if<analysis::ValueId>(&source);
          RequireMeaning(value && value->value < graph_.values.size() &&
              value->value < uses.values.size() && uses.values[value->value] == 1, Error::kOperand);
          const auto* result = std::get_if<analysis::OpResult>(&graph_.values[value->value].origin);
          RequireMeaning(result && result->op.value < graph_.ops.size() &&
              analysis::IsValueOperation<analysis::ValueArrayAllocation>(graph_.ops[result->op.value].operation), Error::kOperand);
          const auto& placement = evaluation_.operations[result->op.value];
          InputAt(0, construct.constructor);
          const bool inline_array = (placement.kind == EvaluationKind::kInline ||
              placement.kind == EvaluationKind::kNestedLiteral) &&
              placement.consumer == analysis::UseId{op.first_use.value + 1};
          if (hosted) {
            RequireMeaning(inline_array || (placement.kind == EvaluationKind::kRoot && placement.temporary), Error::kOperand);
            InputAt(1, array_arguments->array);
            return;
          }
          if (projected) {
            RequireMeaning(constants_.destination == FamilySourceDestination::kCommonJs &&
                tree_.identity.contract == SourceContract::kLanguageSourceV10 && CommonJsConstructHosts(constants_.host_operations) &&
                CanRecompileConstructSpread(evaluation_, op, result->op), Error::kOperand);
            InputAt(1, array_arguments->array);
            return;
          }
          if (ark_spread) {
            RequireMeaning(CanRecompileArkConstructSpread(constants_.destination) &&
                CanRecompileConstructSpread(evaluation_, op, result->op), Error::kOperand);
            InputAt(1, array_arguments->array);
            return;
          }
          if (const auto* arguments = std::get_if<ArgumentRange>(&construct.arguments)) {
            RequireMeaning(placement.kind == EvaluationKind::kRoot && placement.temporary &&
                flow_.expressions[result->op.value].has_value(), Error::kOperand);
            const auto& allocation = tree_.expressions[flow_.expressions[result->op.value]->value].expression;
            const auto* array = std::get_if<ObjectExpr>(&allocation);
            RequireMeaning((array && array->kind == AggregateKind::kArray && !array->elisions) ||
                std::holds_alternative<EmptyArrayExpr>(allocation), Error::kOperand);
            RequireMeaning(arguments->count == (array ? array->properties.count : 0), Error::kOperand);
            for (std::uint32_t a = 0; a < arguments->count; ++a) {
              const auto& member = Node<MemberExpr>(tree_.arguments[arguments->first + a]);
              const auto* key = std::get_if<ComputedKey>(&member.key);
              RequireMeaning(key && Literal<NumberLiteral>(key->expression).bits ==
                  std::bit_cast<std::uint64_t>(static_cast<double>(a)), Error::kOperand);
              InputAt(1, member.base);
            }
            return;
          }
          RequireMeaning(array_arguments && array_arguments->form == ArrayArgumentForm::kExpand && inline_array, Error::kOperand);
          InputAt(1, array_arguments->array);
        } else if constexpr (std::is_same_v<T, analysis::ValueIterResult>) {
          const auto& object = Node<ObjectExpr>(expression);
          const auto* keys = std::get_if<IterResultConstant>(&constants_.operations[i]);
          RequireMeaning(keys && keys->value.value < constants_.name_count &&
              keys->done.value < constants_.name_count &&
              tree_.names[keys->value.value] == u"value" && tree_.names[keys->done.value] == u"done" &&
              object.kind == AggregateKind::kObject && object.buffered == 0 &&
              object.properties.count == IterResultConstant::kProperties && op.use_count == IterResultConstant::kProperties, Error::kConstant);
          const auto& value = tree_.properties[object.properties.first];
          const auto& done = tree_.properties[object.properties.first + 1];
          RequireMeaning(value.key == keys->value && done.key == keys->done &&
              value.kind == ObjectPropertyKind::kData && done.kind == ObjectPropertyKind::kData, Error::kConstant);
          InputAt(0, value.value);
          if (BooleanEvaluation(graph_, ResolveEvaluationOperand(evaluation_, input(1)))) InputAt(1, done.value);
          else {
            const auto& test = Node<BinaryExpr>(done.value);
            RequireMeaning(test.operation == analysis::BinaryOperator::kStrictEqual, Error::kOperator);
            InputAt(1, test.left);
            RequireMeaning(Literal<BooleanLiteral>(test.right).value, Error::kOperand);
          }
        } else if constexpr (std::is_same_v<T,
                                            analysis::ValueArrayAllocation> ||
                             std::is_same_v<T,
                                            analysis::ValueObjectAllocation>) {
          constexpr bool array = std::is_same_v<T, analysis::ValueArrayAllocation>;
          constexpr auto kind = array ? AggregateKind::kArray : AggregateKind::kObject;
          // Literal/TreeFlow verification already proved no observation until
          // initialization completes. Buffered materialization has no user
          // callbacks; folded overwrites keep their own property actions. This
          // correspondence owns fresh identity, not an intermediate heap image.
          original_.operations[i].intrinsic_expression=expression;
          original_.operations[i].completion=OriginalCompletionBoundary::kIntrinsicAction;
          if constexpr (!array) {
            if (operation.literal && RetainedLiteralAllocation(evaluation_, current_)) {
              const auto* buffer = std::get_if<AggregateConstant>(&constants_.operations[i]);
              RequireMeaning(buffer && buffer->kind == kind &&
                  buffer->first <= constants_.properties.size() &&
                  buffer->count <= constants_.properties.size() - buffer->first,
                  Error::kConstant);
              // CloneObjectLiteral may bind buffered methods to the active
              // environment. A relocated buffer may only copy data constants.
              for (const auto& property : constants_.properties.subspan(buffer->first, buffer->count))
                RequireMeaning(std::holds_alternative<TreeLiteral>(property.value), Error::kOperand);
            }
            if (constants_.object_descriptors) {
              const auto& buffers = constants_.object_descriptors->buffers;
              const auto found = std::lower_bound(buffers.begin(), buffers.end(), current_,
                  [&](const auto& buffer, auto id) { return buffer.allocation < id; });
              if (found != buffers.end() && found->allocation == current_) {
                // Keys/values and the complete event list were checked above.
                // Buffer functions bind by their original ordinal, not their
                // new position among explicit descriptor properties.
                const auto& object = Node<ObjectExpr>(expression);
                for (std::uint32_t p = 0; p < object.properties.count; ++p) {
                  const auto& property = tree_.properties[object.properties.first + p];
                  if (property.origin.value == graph_.ops[current_.value].origin.value &&
                      property.kind == ObjectPropertyKind::kMethod)
                    ConsumeBufferedFunction(current_, property.value);
                }
                return;
              }
            }
          }
          if (operation.literal) {
            const auto& object = Node<ObjectExpr>(expression);
            RequireMeaning(object.kind == kind, Error::kOperator);
            const auto* expected = std::get_if<AggregateConstant>(&constants_.operations[i]);
            RequireMeaning(expected && expected->kind == kind && expected->first <= constants_.properties.size() &&
                expected->count <= constants_.properties.size() - expected->first &&
                i < flow_.buffered_properties.size() &&
                flow_.buffered_properties[i] == expected->count &&
                object.properties.count >= expected->count, Error::kConstant);
            for (std::uint32_t p = 0; p < expected->count; ++p) {
              const auto& source = constants_.properties[expected->first + p];
              const auto& actual = tree_.properties[object.properties.first + p];
              RequireMeaning(source.key.value < constants_.name_count, Error::kConstant);
              const auto& source_name = tree_.names[source.key.value];
              RequireMeaning(actual.key && actual.key->value < tree_.names.size(),Error::kConstant);
              const auto& actual_name = tree_.names[actual.key->value];

              RequireMeaning(actual_name == source_name, Error::kConstant);
              RequireMeaning(!std::holds_alternative<BufferedAccessorConstant>(source.value), Error::kConstant);
              const bool method = std::holds_alternative<BufferedMethodConstant>(source.value);
              RequireMeaning(actual.kind == (method ? ObjectPropertyKind::kMethod : ObjectPropertyKind::kData), Error::kConstant);
              if (method) {
                // The next verified binding is this allocation's key ordinal.
                RequireMeaning(!flow_.defined_properties[object.properties.first + p], Error::kOperand);
                ConsumeFunction(current_, p, actual.value);
              } else if (!flow_.defined_properties[object.properties.first + p])
                BufferedLiteral(source.value, actual.value);
            }
            for (auto p = expected->count; p < object.properties.count; ++p) {
              RequireMeaning(tree_.properties[object.properties.first + p].kind == ObjectPropertyKind::kData, Error::kConstant);
            }
            if constexpr (array) return;
            // A folded own definition may replace only the last buffered
            // occurrence of its key. Otherwise a following buffer value would
            // overwrite it. Check actual keys, not NameId equality or a builder
            // supplied lookup; distinct pool entries can spell the same name.
            PhaseArena property_scratch;
            std::pmr::vector<std::uint32_t> order{&property_scratch};
            order.resize(expected->count);
            for (std::uint32_t p = 0; p < expected->count; ++p) order[p] = p;
            const auto key = [&](auto p) -> std::u16string_view {
              return tree_.names[constants_.properties[expected->first + p].key.value];
            };
            std::sort(order.begin(), order.end(), [&](auto a, auto b) {
              const auto x = key(a), y = key(b);
              return x == y ? a < b : x < y;
            });
            for (std::size_t p = 1; p < order.size(); ++p) {
              const auto x = key(order[p - 1]), y = key(order[p]);

              if (x == y) RequireMeaning(!flow_.defined_properties[object.properties.first + order[p - 1]], Error::kConstant);
            }
            return;
          }
          const auto* aggregate = std::get_if<ObjectExpr>(&tree_.expressions[expression.value].expression);
          RequireMeaning(aggregate ? aggregate->kind == kind :
              (array ? std::holds_alternative<EmptyArrayExpr>(tree_.expressions[expression.value].expression) :
                       std::holds_alternative<EmptyObjectExpr>(tree_.expressions[expression.value].expression)), Error::kOperator);
        } else if constexpr (std::is_same_v<T,
                                            analysis::ValueFunctionCreation>) {
          original_.operations[i].intrinsic_expression=expression;
          ConsumeFunction(current_, analysis::kNoLiteralProperty, expression);
        } else if constexpr (std::is_same_v<T, analysis::ValueClassCreation>) {
          original_.operations[i].intrinsic_expression=expression;
          const auto& created = Node<ClassExpr>(expression);
          const auto* bound = std::get_if<std::shared_ptr<const ClassTree>>(&constants_.operations[i]);
          RequireMeaning(bound && *bound && created.definition == *bound, Error::kConstant);
          const auto& definition = *created.definition;
          RequireMeaning(definition.identity == tree_.identity && definition.creation.creator == tree_.method &&
              definition.creation.pc == graph_.origins[op.origin.value].pc &&
              definition.creation.creation.constructor == operation.constructor &&
              definition.creation.creation.literal == operation.literal &&
              definition.creation.creation.length == operation.length &&
              definition.creation.creation.cache_slot == operation.cache_slot &&
              definition.creation.creation.kind == operation.kind && op.use_count == 1, Error::kOperand);
          if(const auto failure=VerifySendableClass(definition,definition.DraftPrepared())) {
            if(failure->kind==SendableError::kWorkLimit)throw Error::kWorkLimit;
            throw Error::kOperand;
          }
          const auto* heritage = std::get_if<analysis::ValueId>(&input(0));
          const bool absent = heritage && graph_.values[heritage->value].domain == analysis::ValueKinds::Hole();
          if (evaluation_.flow == EvaluationFlow::kPhased) {
            RequireMeaning(definition.phase_binding &&
                               definition.phase_binding->Matches(
                                   constants_.class_creator, current_),
                           Error::kOperand);
          }
          RequireMeaning(created.heritage.has_value() != absent &&
              definition.callable ==
                  (absent ? CallableKind::kBaseConstructor : CallableKind::kDerivedConstructor), Error::kOperand);
          if (definition.constructor) {
            const auto& family = definition.constructor->Family();
            RequireMeaning(family.members[family.root.value].tree.callable == definition.callable, Error::kOperand);
          }
          if (created.heritage) InputAt(0, *created.heritage);
          const auto keys = class_keys_ ? class_keys_->ForClass(current_) : std::span<const ClassKeyEvaluation>{};
          const auto timing = class_keys_ ? class_keys_->Timing(current_, constants_.destination) : ClassKeyTiming::kPortable;
          std::size_t expected = keys.size();
          for (const auto& member : definition.definitions) {
            if (!DirectClassKey(graph_, member.site)) continue;
            RequireMeaning(keys.empty() && expected < created.keys.count, Error::kOperand);
            const auto use = std::get<ComputedMemberKey>(member.site.key).use;
            Input(graph_.uses[use.value].operand, tree_.arguments[created.keys.first + expected++], use);
          }
          RequireMeaning(created.keys.count == expected && created.key_timing == timing &&
              CanEmitClassKeyTiming(timing, constants_.destination), Error::kOperand);
          for (std::size_t index = 0; index < keys.size(); ++index) {
            const auto expression = tree_.arguments[created.keys.first + index];
            RequireMeaning(flow_.expressions[keys[index].conversion.value] == expression, Error::kOperand);
          }
        } else if constexpr (std::is_same_v<T, analysis::ValueIteratorAcquire> ||
                             std::is_same_v<T, analysis::ValueObjectCheck>) {
          if constexpr (std::is_same_v<T, analysis::ValueIteratorAcquire>)
            RequireMeaning(operation.mode == analysis::IteratorMode::kSync, Error::kOperator);
          constexpr auto kind = std::is_same_v<T, analysis::ValueIteratorAcquire>
              ? IteratorHostOperation::kAcquire : IteratorHostOperation::kCheckObject;
          const auto& host = Node<HostIteratorExpr>(expression);
          RequireMeaning(host.operation == kind, Error::kOperator);
          InputAt(0, host.operand);
          // Catch staging needs the checked primitive's own Before and
          // exception port, including when its result has another owner.
          original_.operations[i].intrinsic_expression = expression;
          original_.operations[i].completion = OriginalCompletionBoundary::kIntrinsicAction;
        } else {
          static_assert(
              std::is_same_v<T, analysis::ValueEnumeration> ||
              std::is_same_v<T, analysis::ValueArraySpread> ||
              std::is_same_v<T, analysis::ValueSuperCall> ||
              std::is_same_v<T, analysis::ValueDefineAccessor> ||
              std::is_same_v<T, analysis::ValueHole> ||
              std::is_same_v<T, analysis::ValueEnvironmentPush> ||
              std::is_same_v<T, analysis::ValueEnvironmentPop> ||
              std::is_same_v<T, analysis::ValueCurrentEnvironment> ||
              std::is_same_v<T, analysis::CreatePrivateNames> ||
              std::is_same_v<T, analysis::PushSendableEnvironment> ||
              std::is_same_v<T, analysis::SendableStore> ||
              std::is_same_v<T, analysis::ValueNop> ||
              std::is_same_v<T, analysis::ValueConcurrentNotification> ||
              std::is_same_v<T, analysis::ValueDebugger> ||
              std::is_same_v<T, analysis::ValueJump>);
          throw Error::kUnsupportedOperation;
        }
      }, op.operation);
      if(op.result && !analysis::IsValueOperation<analysis::ValueCopyProperties>(op.operation) &&
          (original_.action_region_members.empty()||!original_.action_region_members[i]))
        original_.operations[i].result_expression=expression;
    }
    // A plain assignment cannot be relabeled as a descriptor installation.
    for (const auto& item : tree_.expressions) {
      const auto* assignment = std::get_if<AssignmentExpr>(&item.expression);
      if (!assignment || assignment->installation == MemberInstallation::kNone) continue;
      RequireMeaning(installations != 0, Error::kOperator);
      --installations;
    }
    RequireMeaning(installations == 0, Error::kOperator);
    for (const auto seen : functions_seen_) { RequireMeaning(seen, Error::kOperand); }
    RequireMeaning(next_module == evaluation_.modules.size(), Error::kOperand);
    RequireMeaning(next_capture == original_.action_regions.size(), Error::kOperand);
    // One indexed scatter retains successful region exits independently of
    // block numbering, storage order, or individual raw result Commit sites.
    if(!original_.action_regions.empty())for(std::size_t i=0;i<graph_.phases.size();++i) {
      const auto& phase=graph_.phases[i];
      if(!phase.operation||phase.phase!=analysis::ExceptionPhase::kCommit)continue;
      const auto owner=original_.action_region_members[phase.operation->value];
      if(owner&&original_.action_regions[owner->value].exit==*phase.operation)
        original_.action_regions[owner->value].commit=analysis::WorkBlockId{static_cast<std::uint32_t>(i)};
    }
    CopyInputs();
    original_.object_installations = IndexObjectInstallationPorts(graph_, evaluation_, tree_, flow_);
    // RecoveryFlow maps the complete installation group, then the common
    // effect refinement verifies its inevitable, non-observing completion.
    // Operand provenance alone is not a publication witness.
  }

 private:
  void CheckPrivateClassInstallations() {
    for (const auto& installation : PrivateInstallations(evaluation_)) {
      const auto creation = installation.Creation();
      const auto store = installation.Store();
      const auto event = installation.Installation();
      const auto& owners = evaluation_.class_projection.owners;
      const auto& window = installation.FieldWindow();
      const auto* templates = installation.Templates();
      RequireMeaning(installation.Matches(graph_) && window && (window->fields || window->instance_brand) &&
          window->methods == (templates ? templates->methods.size() : 0) &&
          window->instance_brand.has_value() == (templates != nullptr) &&
          creation.value < flow_.expressions.size() && flow_.expressions[creation.value] &&
          store.value < owners.size() && owners[store.value] == creation &&
          event.value < owners.size() && owners[event.value] == creation,
          Error::kUnsupportedOperation);
      const auto& klass = Node<ClassExpr>(*flow_.expressions[creation.value]);
      const auto* definition = std::get_if<std::shared_ptr<const ClassTree>>(&constants_.operations[creation.value]);
      RequireMeaning(definition && *definition && klass.definition == *definition &&
          (*definition)->operation == creation, Error::kConstant);
      const auto& tree = **definition;
      RequireMeaning(tree.installed_methods.has_value() == (templates != nullptr) &&
          (!templates || (tree.installed_methods->table.get() == templates &&
                          tree.installed_methods->operation == event)), Error::kConstant);
      // The unchanged layout can construct the parent's capture destinations.
      // Its members become executable only after the record fills this object
      // and checks the completed instance initializer against the same event.
      if (!tree.constructor) {
        RequireMeaning(!tree.instance_fields, Error::kConstant);
        continue;
      }
      RequireMeaning(tree.BodiesPrepared() && tree.instance_fields, Error::kConstant);
      const auto& fields = *tree.instance_fields;
      const auto& occurrence = fields.context.InitializerSite();
      const auto* site = fields.context.CreationSite();
      const auto pc = tree.creation.original_pc.value_or(tree.creation.pc);
      const auto method_id = fields.site.method;
      RequireMeaning(method_id.value < owners.size() && owners[method_id.value] == creation &&
          method_id.value < graph_.ops.size(), Error::kConstant);
      RequireMeaning(fields.site.creation == creation && fields.site.store == store &&
          occurrence && occurrence->kind == ClassInitializerKind::kInstance &&
          occurrence->creation == creation && occurrence->method == method_id &&
          occurrence->private_class == pc && occurrence->private_field_count == window->fields &&
          MatchesInitializerCreation(graph_, method_id, tree_.method, site) &&
          fields.Tree().identity == tree_.identity && fields.Tree().method == site->target &&
          fields.Flow().original, Error::kConstant);
      if (tree.initializer) {
        const auto& initializer = *tree.initializer;
        const auto& context = initializer.context.InitializerSite();
        if (context && context->private_class) {
          const auto& call = initializer.call;
          RequireMeaning(context->kind == ClassInitializerKind::kStatic && context->private_class == pc &&
              context->private_field_count == window->fields && context->creation == creation &&
              context->method == call.method && tree.initializer_site == call &&
              call.call.value < owners.size() && owners[call.call.value] == creation &&
              call.method.value < owners.size() && owners[call.method.value] == creation &&
              initializer.Flow().original, Error::kConstant);
        }
      }
    }
  }
  PhaseArena& operand_scratch_;
  std::pmr::vector<std::uint8_t> functions_seen_{&operand_scratch_};
  void ConsumeFunction(analysis::OpId creation, std::uint32_t property, ExprId expression) {
    const auto key = std::pair(creation, property);
    const auto found = std::lower_bound(evaluation_.functions.begin(), evaluation_.functions.end(), key,
        [&](const auto& binding, auto sought) { return binding.Key() < sought; });
    RequireMeaning(found != evaluation_.functions.end() && found->Key() == key, Error::kOperand);
    const auto index = static_cast<std::size_t>(found - evaluation_.functions.begin());
    RequireMeaning(!functions_seen_[index], Error::kOperand); functions_seen_[index] = 1;
    const auto& created = Node<FunctionExpr>(expression);
    RequireMeaning(found->child != tree_.owner && created.child == found->child &&
        created.captures.count == found->captures.size(), Error::kOperand);
    for (std::size_t c = 0; c < found->captures.size(); ++c) {
      const auto cell = found->captures[c];
      RequireMeaning(cell.value < flow_.cells.size() && flow_.cells[cell.value] &&
          tree_.closure_captures[created.captures.first + c] == *flow_.cells[cell.value], Error::kOperand);
    }
  }
  std::pmr::vector<std::pair<FunctionOwnerId, std::size_t>> function_children_{&operand_scratch_};
  void ConsumeBufferedFunction(analysis::OpId allocation, ExprId expression) {
    const auto& created = Node<FunctionExpr>(expression);
    const auto found = std::lower_bound(function_children_.begin(), function_children_.end(), created.child,
        [&](const auto& entry, auto child) { return entry.first < child; });
    RequireMeaning(found != function_children_.end() && found->first == created.child, Error::kOperand);
    const auto& binding = evaluation_.functions[found->second];
    RequireMeaning(binding.creation == allocation && binding.property != analysis::kNoLiteralProperty, Error::kOperand);
    ConsumeFunction(allocation, binding.property, expression);
  }
  void PropertyReceiver(analysis::PropertyLookup lookup, ExprId access, ExprId base) {
    if (lookup == analysis::PropertyLookup::kSuper) {
      RequireMeaning(tree_.home_object == HomeObjectBinding::kObject ||
          tree_.home_object == HomeObjectBinding::kClass ||
          tree_.home_object == HomeObjectBinding::kLexicalClass, Error::kSuperHomeObject);
      RequireMeaning(SuperReceiverForm(tree_, base).has_value(), Error::kSuperReceiver);
    }
    // Only publish an occurrence after the normal operand check ties the
    // printed base to the original use. Capture/symbol identity alone is weaker.
    InputAt(0, base);
    if (lookup != analysis::PropertyLookup::kSuper || super_receivers_.empty()) return;
    const auto use = graph_.ops[current_.value].first_use;
    if (!std::binary_search(super_receivers_.begin(), super_receivers_.end(), use, [&](auto a, auto b) {
          return a < b;
        })) return;
    RequireMeaning(original_.super_receivers.size() < original_.super_receivers.capacity(), Error::kOperand);
    original_.super_receivers.push_back({access, base, use});
  }
  void CheckSuperStore(ExprId rhs, std::span<const std::uint8_t> safety) {
    RequireMeaning(tree_.strictness == Strictness::kStrict, Error::kSuperHomeObject);
    RequireMeaning(rhs.value<safety.size() && safety[rhs.value],Error::kSuperStoreOrder);
  }
  void CheckSuperKey(const analysis::ValueOperand& input, ExprId access) {
    // Ark captures and checks the super base before ToPropertyKey. In
    // ECMAScript key coercion can run first and even replace the prototype.
    // An already proved primitive key makes this difference unobservable.
    if (CoercionPrimitive(graph_, ResolveEvaluationOperand(evaluation_, input))) return;
    // A checked module can publish this expression for Ark recompilation.
    // es2panda's LoadSuperProperty/StoreSuperProperty emit the same by-value
    // lookup. The surrounding operand and flow checks still own receiver,
    // key evaluation, argument evaluation and store order.
    if (tree_.identity.contract == SourceContract::kLanguageSourceV10 &&
        IsModuleFamilyDestination(constants_.destination)) {
      original_.requires_ark_super_keys = true;
      return;
    }
    auto location = OperationLocation(graph_, current_, tree_.method);
    location.expression = access;
    throw TreeSemanticFailure{Error::kSuperKeyDomain, {}, location};
  }

  // This store's cell when it is that cell's deferred TDZ initialization.
  std::optional<CellId> DeferredCell() const {
    if (!evaluation_.cells || current_.value >= evaluation_.cells->cells.operations.size()) return {};
    const auto cell = evaluation_.cells->cells.operations[current_.value];
    const auto& deferred = evaluation_.cells->deferred;
    if (!cell || cell->value >= deferred.size() || deferred[cell->value] != current_) return {};
    return cell;
  }
  SymbolId CellSymbol(ExprId expression,CellAccessKind kind) {
    RequireMeaning(bool(evaluation_.cells), Error::kOperand);
    const auto cell = evaluation_.cells->cells.operations[current_.value];
    RequireMeaning(cell && cell->value < flow_.cells.size() && flow_.cells[cell->value], Error::kOperand);
    RequireMeaning(original_.cells&&cell->value<original_.cells->bindings.size()&&
        original_.cells->bindings[cell->value].binding==*flow_.cells[cell->value]&&
        !original_.cells->references[current_.value],Error::kOperand);
    original_.cells->references[current_.value]=OriginalCellReference{*cell,kind,expression};
    return *flow_.cells[cell->value];
  }
  bool InitializedCaptureRead() {
    const auto* phase = constants_.class_creator.Phase();
    const auto* capture = constants_.incoming_capture_cells;
    if (!phase || !capture || capture->child != tree_.method || capture->identity != tree_.identity ||
        capture->child_revision != graph_.revision || capture->child_cfg != graph_.cfg_revision ||
        &phase->Phases().Graph() != &graph_) return false;
    const auto& reference = *original_.cells->references[current_.value];
    const auto& cell = original_.cells->bindings[reference.cell.value];
    const auto* depth = std::get_if<analysis::CapturedDepth>(&cell.storage.environment);
    if (!depth || tree_.symbols[cell.binding.value].kind != BindingKind::kCapture) return false;
    const auto& operation = graph_.ops[current_.value];
    if (!operation.result || !graph_.values[operation.result->value].domain.IsLanguage()) return false;
    const auto site = graph_.origins[operation.origin.value].site;
    const auto accesses = phase->CaptureAccesses();
    const auto found = std::ranges::lower_bound(accesses, analysis::InstructionId{site.value}, {}, &InputCaptureAccess::instruction);
    if (found == accesses.end() || found->instruction.value != site.value || found->kind != analysis::LocalAccessKind::kLoad)
      return false;
    const auto ordinal = static_cast<std::size_t>(found - accesses.begin());
    const auto uses = phase->Captures();
    if (ordinal >= uses.size() || ordinal >= capture->input.bindings.size()) return false;
    const auto& use = uses[ordinal];
    const auto& bound = capture->input.bindings[ordinal];
    return use.domain == analysis::CaptureDomain::kLanguage && bound.domain == use.domain &&
        use.cell.depth == *depth && use.cell.slot.value == cell.storage.slot.value &&
        !bound.deferred && std::holds_alternative<analysis::LocalCell>(bound.cell);
  }
  const CarriedAccess* CarriedAt(analysis::OpId operation) const {
    if (operation.value >= flow_.carried_accesses.size() || !flow_.carried_accesses[operation.value]) return nullptr;
    return &*flow_.carried_accesses[operation.value];
  }
  void RetainCarried(analysis::OpId operation, OriginalCarriedAccessKind kind, CellId cell,
                     ExprId expression, std::optional<analysis::OpId> load = {},
                     std::shared_ptr<const NamedTdzConstant> name = {}) {
    RequireMeaning(operation.value < original_.carried_accesses.size() &&
        !original_.carried_accesses[operation.value] &&
        cell.value < flow_.cells.size() && flow_.cells[cell.value], Error::kOperand);
    auto binding = *flow_.cells[cell.value];
    const auto* input = load ? CarriedAt(*load) : nullptr;
    const bool pending = input && input->pending;
    if (pending) {
      const auto* slot = FindCarriedSlot(flow_.carried_declarations, cell);
      RequireMeaning(slot && !name, Error::kOperand);
      binding = slot->pending;
    }
    original_.carried_accesses[operation.value] = {kind, cell, expression, binding,
        load, std::move(name), pending};
  }
  void CarriedGuardedOperand(const CarriedAccess& access, CarriedSlotBinding binding,
                             ExprId expression, std::size_t& next_capture) {
    const auto exit = *GuardedPeer(evaluation_, current_);
    const auto* guard = CarriedAt(exit);
    RequireMeaning(guard && guard->kind == CarriedAccessKind::kGuard && guard->cell == access.cell &&
        guard->load == current_ && flow_.expressions[exit.value] == expression &&
        next_capture < original_.action_regions.size(), Error::kOperand);
    const auto* named = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&constants_.operations[exit.value]);
    RequireMeaning(named && *named && (*named)->spelling, Error::kConstant);
    // Charge the comparison and grammar check for the name emitted twice at
    // this exact source occurrence. Pool decoding still shares the spelling.
    const auto checked = VerifyCarriedSlotGuardedRead(graph_, exit, constants_, tree_, binding, expression,
        origin_, tree_.expressions[expression.value].origin);
    RequireMeaning(checked && CellSymbol(checked->test_state, CellAccessKind::kLoad) == binding.state, Error::kOperand);
    RetainCarried(current_, OriginalCarriedAccessKind::kLoad, access.cell, expression);
    RetainCarried(exit, OriginalCarriedAccessKind::kGuard, access.cell, expression, current_, *named);
    const OriginalActionRegionId region{static_cast<std::uint32_t>(next_capture++)};
    original_.action_regions[region.value] = {expression, current_, exit, current_, binding.state,
        {}, OriginalReadKind::kCarriedCapture};
    original_.action_region_members[current_.value] = original_.action_region_members[exit.value] = region;
  }
  bool CarriedOperand(ExprId expression, std::size_t& next_capture) {
    const auto* found = CarriedAt(current_);
    if (!found) return false;
    const auto& access = *found;
    RequireMeaning(access.cell.value < flow_.cells.size() && flow_.cells[access.cell.value] &&
        evaluation_.cells && evaluation_.cells->cells.operations[current_.value] == access.cell,
        Error::kOperand);
    const auto state = *flow_.cells[access.cell.value];
    const bool incoming = std::holds_alternative<IncomingCell>(evaluation_.cells->cells.cells[access.cell.value].storage);
    RequireMeaning(!incoming || constants_.carried_cells, Error::kOperand);
    auto storage = state;
    if (access.UsesPending()) {
      RequireMeaning(!incoming, Error::kOperand);
      const auto* slot = FindCarriedSlot(flow_.carried_declarations, access.cell);
      RequireMeaning(slot != nullptr, Error::kOperand);
      storage = slot->pending;
    }
    const auto expected_key = incoming ? std::optional{constants_.carried_cells->value_key} : std::nullopt;
    switch (access.kind) {
      case CarriedAccessKind::kSnapshot: {
        RequireMeaning(!incoming && CellSymbol(expression, CellAccessKind::kLoad) == state &&
            VerifyCarriedSlotStateValue(tree_, state, expression, origin_), Error::kOperand);
        original_.operations[current_.value].intrinsic_expression = expression;
        return true;
      }
      case CarriedAccessKind::kLoad: {
        if (GuardedInput(evaluation_, current_)) {
          RequireMeaning(expected_key.has_value(), Error::kOperand);
          CarriedGuardedOperand(access, {state, *expected_key}, expression, next_capture);
          return true;
        }
        const auto& member = Node<MemberExpr>(expression);
        const auto* key = std::get_if<NameId>(&member.key);
        RequireMeaning(key && (!expected_key || *key == *expected_key) &&
            CellSymbol(member.base, CellAccessKind::kLoad) == state &&
            VerifyCarriedSlotRead(tree_, {storage, *key}, expression, origin_),
            Error::kOperand);
        if (incoming) RetainCarried(current_, OriginalCarriedAccessKind::kLoad, access.cell, expression);
        original_.operations[current_.value].intrinsic_expression = expression;
        return true;
      }
      case CarriedAccessKind::kStore: {
        const auto& consumers = evaluation_.assignment_consumers;
        const bool consumed = current_.value < consumers.size() && consumers[current_.value].has_value();
        const auto stored = InspectCarriedSlotStore(tree_, storage, expression, origin_,
            consumed ? CarriedStoreResult::kValue : CarriedStoreResult::kDiscarded, expected_key);
        RequireMeaning(stored.has_value(), Error::kOperand);
        const auto value = tree_.properties[stored->property.value].value;
        RequireMeaning(CellSymbol(stored->syntax.write, CellAccessKind::kStore) == state, Error::kOperand);
        InputAt(0, value);
        const auto& use = graph_.uses[graph_.ops[current_.value].first_use.value];
        Store(stored->syntax.write, storage, value, use.operand);
        if (incoming) RetainCarried(current_, OriginalCarriedAccessKind::kStore, access.cell, expression);
        return true;
      }
      case CarriedAccessKind::kRestore: {
        const auto saved = CarriedRestoreInput(tree_, expression, storage, origin_);
        RequireMeaning(saved.has_value(), Error::kOperand);
        InputAt(0, *saved);
        Store(expression, storage, *saved, graph_.uses[graph_.ops[current_.value].first_use.value].operand);
        return true;
      }
      case CarriedAccessKind::kGuard: break;
    }
    throw Error::kOperand;
  }
  ExprId StageRoot(analysis::OpId operation, analysis::EdgeId edge, bool after_operands) const {
    const auto root = *flow_.expressions[operation.value];
    if (after_operands || flow_.staged_values.empty()) return root;
    const auto owns_prefix = [&](ExprId id) {
      const auto& prefix = tree_.expressions[id.value];
      if (prefix.origin.value != graph_.ops[operation.value].origin.value) return false;
      const auto* sequence = std::get_if<SequenceExpr>(&prefix.expression);
      if (!sequence) return false;
      const auto* origin = std::get_if<EdgeOrigin>(&tree_.origins[tree_.expressions[sequence->left.value].origin.value]);
      return origin && origin->edge == edge;
    };
    if (const auto initializer = flow_.Initializer(operation)) {
      const auto key = tree_.properties[initializer->value].computed_key;
      if (key && flow_.staged_values[key->value] && owns_prefix(*key)) return *flow_.staged_values[key->value];
    }
    const auto* member = std::get_if<MemberExpr>(&tree_.expressions[root.value].expression);
    if (!member) return root;
    const auto body = flow_.staged_values[member->base.value];
    if (!body) return root;
    // EmbeddedStages has already matched and stripped the copy sequence.
    // A member Reference starts before its wrapped base. This edge's save
    // precedes the checked base body and the original property lookup.
    return owns_prefix(member->base) ? *body : root;
  }
  void CopyInputs() {
    if (!evaluation_.phis) return;
    RequireMeaning(flow_.copies.size() == evaluation_.phis->bundles.size(), Error::kOperand);
    input_position_ = InputPosition::kEdgeCopy;
    const auto& emission = evaluation_.exception_emission;
    RequireMeaning(flow_.shared_stages.size() == emission.assignments.size(), Error::kOperand);
    std::size_t local_coverage = 0;
    for (const auto& copies : flow_.copies) {
      if (copies.embedded_stage) local_coverage += copies.expressions.size();
    }
    const auto result_copy = [&](std::size_t copy) {
      return flow_.result_stages && flow_.result_stages->copies[copy].has_value();
    };
    const auto replaced_stage = [&](analysis::EdgeId edge) {
      return original_.iterations && original_.iterations->view.exit_copies.ReplacesStage(edge);
    };
    std::size_t shared_coverage = 0, result_coverage = 0;
    for (const auto& cover : emission.coverage) {
      shared_coverage += !result_copy(cover.copy) && !replaced_stage(cover.edge);
    }
    if (flow_.result_stages) for (const auto& copy : flow_.result_stages->copies) {
      result_coverage += copy.has_value();
    }
    if (flow_.result_stages) {
      const auto range = flow_.result_stages->invocation;
      for (std::size_t i = range.first; i < range.first + range.count; ++i) {
        const auto root = flow_.result_assignments[i];
        origin_ = tree_.expressions[root.value].origin;
        Input(flow_.result_stages->writes[i].value, Node<AssignmentExpr>(root).value);
      }
    }
    original_.exception_stages.resize(shared_coverage + local_coverage + result_coverage);
    // Evaluation verification rebuilds equivalence to each original copy.
    // Check each physical write once and preserve every covered throw below.
    for (const auto& group : emission.groups) {
      if (replaced_stage(std::get<ThrowCopies>(evaluation_.exceptions->placements[group.bundle]).edge)) continue;
      for (auto i = group.first; i < group.first + group.count; ++i) {
        const auto& assignment = emission.assignments[i];
        if (flow_.result_stages && flow_.result_stages->saved_slots[assignment.slot.value]) continue;
        const auto root = flow_.shared_stages[i];
        origin_ = tree_.expressions[root.value].origin;
        Input(assignment.source, Node<AssignmentExpr>(root).value);
      }
    }
    std::size_t covered = 0;
    for (const auto& cover : emission.coverage) {
      if (result_copy(cover.copy) || replaced_stage(cover.edge)) continue;
      const auto root = flow_.shared_stages[cover.assignment];
      const auto& group = emission.groups[cover.group];
      RequireMeaning(flow_.expressions[group.root.value].has_value(), Error::kOperand);
      const auto edge = std::get<ThrowCopies>(evaluation_.exceptions->placements[group.bundle]).edge;
      const bool tail = group.position == StagePosition::kAfterOperands;
      original_.exception_stages[covered++] = {root, StageRoot(group.root, edge, tail),
          group.entry, cover.operation, cover.edge, group.handler, tail};
    }
    for (std::size_t i = 0; i < flow_.copies.size(); ++i) {
      const auto& copies = flow_.copies[i];
      const auto* edge = std::get_if<analysis::EdgeId>(&copies.incoming);
      const bool suppressed = edge && ((!flow_.enumeration_copy_placements.empty() &&
              flow_.enumeration_copy_placements[edge->value] != ForInCopyPlacement::kOriginal) ||
              (original_.iterations && original_.iterations->view.exit_copies.Suppresses(*edge)));
      if (suppressed) {
        RequireMeaning(!copies.selected && !copies.embedded_stage && !copies.stage_group &&
            copies.expressions.empty() && copies.temporaries.empty(), Error::kOperand);
        if (!flow_.result_stages) continue;
      }
      const auto* stage = evaluation_.exceptions ?
          std::get_if<ThrowCopies>(&evaluation_.exceptions->placements[i]) : nullptr;
      if (stage) {
        const auto& bundle = evaluation_.phis->bundles[i];
        std::size_t prefix_count = 0;
        // Native iteration can replace the physical prefixes for some slots
        // of this edge. Result saves still owe a reaching write at this throw.
        for (std::size_t c = bundle.first; c < std::size_t(bundle.first) + bundle.count; ++c) {
          if (result_copy(c)) {
            const auto id = *flow_.result_stages->copies[c];
            const auto& write = flow_.result_stages->writes[id.value];
            const auto assignment = flow_.result_assignments[id.value];
            const auto value = write.producer ? flow_.expressions[write.producer->value] :
                std::optional{Node<AssignmentExpr>(assignment).value};
            RequireMeaning(value.has_value(), Error::kOperand);
            original_.exception_stages[covered++] = {assignment, *value,
                write.producer, stage->operation, stage->edge, stage->handler};
          } else if (!suppressed) prefix_count += !ProtocolConsumedCopy(*evaluation_.exceptions, *evaluation_.phis, c);
        }
        if (suppressed) continue;
        if (!emission.bundles.empty() && emission.bundles[i]) {
          RequireMeaning(copies.stage_group == emission.bundles[i] && !copies.embedded_stage && copies.expressions.empty() && copies.temporaries.empty(), Error::kOperand);
          continue;
        }
        RequireMeaning(!copies.stage_group, Error::kOperand);
        RequireMeaning(copies.expressions.size() == prefix_count && copies.temporaries.empty(), Error::kOperand);
        for (std::uint32_t j = 0, placed = 0; j < bundle.count; ++j) {
          if(ProtocolConsumedCopy(*evaluation_.exceptions,*evaluation_.phis,bundle.first+j) || result_copy(bundle.first+j))continue;
          const auto root = copies.expressions[placed++];
          origin_ = tree_.expressions[root.value].origin;
          // Snapshot the pre-throw operand, not a normal result or a cycle
          // temporary from the abstract exceptional parallel-copy schedule.
          Input(evaluation_.phis->copies[bundle.first + j].source, Node<AssignmentExpr>(root).value);
          if (copies.embedded_stage) {
            // A local prefix keeps its own original throw port. Publication
            // proves the same availability, reaching value and execution count
            // as a shared group; the expression wrapper is not that proof.
            RequireMeaning(flow_.expressions[stage->operation.value].has_value(), Error::kOperand);
            original_.exception_stages[covered++] = {root, StageRoot(stage->operation, stage->edge, copies.stage_after_operands),
                stage->operation, stage->operation, stage->edge, stage->handler, copies.stage_after_operands};
          }
        }
        continue;
      }
      if (suppressed) continue;
      RequireMeaning(!copies.embedded_stage, Error::kOperand);
      const auto& schedule = evaluation_.phis->bundles[i].schedule;
      if (copies.selected) {
        RequireMeaning(copies.expressions.empty() && copies.temporaries.empty() && schedule.steps.size() == 1, Error::kOperand);
        origin_ = tree_.expressions[copies.selected->value].origin;
        const auto& operand = std::get<analysis::ValueOperand>(schedule.steps[0].source);
        std::optional<analysis::UseId> forwarded;
        if (const auto* value = std::get_if<analysis::ValueId>(&operand);
            value && !evaluation_.logical_values.empty() && evaluation_.logical_values[value->value] &&
            !SavedSelection(evaluation_, *value)) {  // a saved selection's keep edge reads its symbol
          forwarded = evaluation_.operations[evaluation_.logical_values[value->value]->value].consumer;
          RequireMeaning(forwarded && forwarded->value < graph_.uses.size(), Error::kOperand);
          const auto& use = graph_.uses[forwarded->value];
          const auto* destination = std::get_if<analysis::ValueId>(&schedule.steps[0].destination);
          const auto* edge = use.incoming ? std::get_if<analysis::EdgeId>(&*use.incoming) : nullptr;
          const auto* incoming = std::get_if<analysis::EdgeId>(&evaluation_.phis->bundles[i].incoming);
          const auto* predicate = std::get_if<analysis::OpId>(&use.owner);
          if (predicate && !flow_.logical_operations.empty() && flow_.logical_operations[predicate->value]) {
            // A fused selected LHS is evaluated once by native &&/||. Its
            // predicate and keep-edge occurrence share that same left subtree.
            RequireMeaning(flow_.expressions[predicate->value].has_value() &&
                Node<LogicalExpr>(*flow_.expressions[predicate->value]).left == *copies.selected, Error::kOperand);
          } else RequireMeaning(destination && use.owner == decltype(use.owner){*destination} &&
              edge && incoming && *edge == *incoming && use.role == analysis::OperandRole::kPhiInput, Error::kOperand);
        }
        // A shared native LHS may save its value at the predicate occurrence.
        // The keep edge retains that evaluated value, never executes its save
        // again. Bind the copy to the freshly checked predicate input, which
        // may be composed with other expressions before testing its truth.
        const auto retain_predicate = [&](std::optional<analysis::UseId> input) {
          const auto* owner = input ? std::get_if<analysis::OpId>(&graph_.uses[input->value].owner) : nullptr;
          if (!owner || flow_.logical_operations.empty() || !flow_.logical_operations[owner->value] ||
              !flow_.expressions[owner->value]) return false;
          const bool selected = !flow_.selection_truths.empty() && flow_.selection_truths[owner->value] &&
              flow_.selection_truths[owner->value]->input == *copies.selected;
          const auto* logical = std::get_if<LogicalExpr>(
              &tree_.expressions[flow_.expressions[owner->value]->value].expression);
          if (!selected && (!logical || logical->left != *copies.selected)) return false;
          const auto previous = input_position_;
          input_position_ = InputPosition::kOperand;
          Input(operand, *copies.selected, input);
          input_position_ = previous;
          return true;
        };
        bool retained = false;
        if (const auto* value = std::get_if<analysis::ValueId>(&operand)) {
          if (SavedSelection(evaluation_, *value) && !evaluation_.logical_values.empty() &&
              evaluation_.logical_values[value->value]) {
            const auto branch = *evaluation_.logical_values[value->value];
            retained = retain_predicate(evaluation_.operations[branch.value].consumer);
          }
          if (const auto* source = std::get_if<analysis::OpResult>(&graph_.values[value->value].origin);
              !retained && source) {
            const auto& placement = evaluation_.operations[source->op.value];
            if (placement.kind == EvaluationKind::kPredicateSnapshot)
              retained = retain_predicate(placement.consumer);
          }
        }
        if (!retained) {
          const auto input = evaluation_.phis->bundles[i].expression_input;
          Input(operand, *copies.selected, input && AssignmentProducer(evaluation_, *input) ? input : forwarded);
        }
        continue;
      }
      RequireMeaning(copies.expressions.size() == schedule.steps.size(), Error::kOperand);
      for (std::size_t j = 0; j < copies.expressions.size(); ++j) {
        const auto root = copies.expressions[j];
        const auto& assignment = Node<AssignmentExpr>(root);
        origin_ = tree_.expressions[root.value].origin;
        const auto& source = schedule.steps[j].source;
        if (const auto* temporary = std::get_if<CopyTempId>(&source)) {
          RequireMeaning(temporary->value < copies.temporaries.size() &&
              copies.temporaries[temporary->value].has_value(), Error::kOperand);
          LeafOrigin(assignment.value);
          RequireMeaning(Node<SymbolExpr>(assignment.value).symbol ==
              *copies.temporaries[temporary->value], Error::kOperand);
        } else {
          const auto input = evaluation_.phis->bundles[i].expression_input;
          Input(std::get<analysis::ValueOperand>(source), assignment.value,
              schedule.steps.size() == 1 ? input : std::nullopt);
        }
      }
    }
    RequireMeaning(covered == original_.exception_stages.size(), Error::kOperand);
    const auto& forwarded = flow_.forwarded_stages;
    original_.forwarded_exception_stages.resize(forwarded.assignments.size());
    for (std::uint32_t op = 0; op < forwarded.before.size(); ++op) {
      const auto& site = forwarded.before[op]; if (!site) continue;
      for (auto i = site->first; i < site->first + site->count; ++i) {
        const auto root = flow_.forwarded_stage_assignments[i];
        RequireMeaning(root.has_value(), Error::kOperand);
        origin_ = tree_.expressions[root->value].origin;
        Input(forwarded.assignments[i].source, Node<AssignmentExpr>(*root).value);
        original_.forwarded_exception_stages[i] = {{site->entry, analysis::OpId{op}, site->handler}, *root};
      }
    }
    const auto save_steps = [&](const LoopStepStages& plan, const auto& expressions,
        const auto& setup, auto& assignments, auto& setup_assignments) {
      assignments.resize(plan.assignment_count);
      setup_assignments.resize(plan.slots.size());
      for (std::size_t i = 0; i < plan.slots.size(); ++i) {
        setup_assignments[i] = setup(plan.slots[i]);
      }
      for (const auto& edge : plan.edges) for (std::uint32_t j = 0; j < edge.count; ++j) {
        const auto i = edge.first_assignment + j;
        const auto at = expressions[i];
        RequireMeaning(at.has_value(), Error::kOperand);
        origin_ = tree_.expressions[at->value].origin;
        const auto value = plan.slots[edge.first_slot + j].repeat_value;
        RequireMeaning(value.has_value(), Error::kOperand);
        Input(*value, Node<AssignmentExpr>(*at).value);
        assignments[i] = *at;
      }
    };
    if (original_.iterations && !original_.iterations->view.step_stages.demands.empty()) {
      RequireMeaning(flow_.for_of.has_value(), Error::kOperand);
      auto& iterations = *original_.iterations;
      save_steps(iterations.view.step_stages, flow_.for_of->step_assignments,
          [&](const LoopStepSlot& slot) -> ExprId {
            const auto id = slot.setup_assignment;
            if (slot.setup == LoopStepSave::kStage) return flow_.shared_stages[id];
            RequireMeaning(id < flow_.close_assignments.size() && flow_.close_assignments[id].has_value(), Error::kOperand);
            return *flow_.close_assignments[id];
          }, iterations.step_assignments, iterations.step_setup_assignments);
    }
    if (!original_.enumeration_steps.plan.demands.empty()) {
      auto& steps = original_.enumeration_steps;
      save_steps(steps.plan, flow_.enumeration_step_assignments, [&](const LoopStepSlot& slot) {
        const auto id = slot.setup_assignment;
        RequireMeaning(slot.setup == LoopStepSave::kStage, Error::kOperand);
        RequireMeaning(flow_.forwarded_stage_assignments[id].has_value(), Error::kOperand);
        return *flow_.forwarded_stage_assignments[id];
      }, steps.assignments, steps.setup_assignments);
    }
    if (!flow_.close_assignments.empty()) {
      RequireMeaning(original_.iterations.has_value(), Error::kOperand);
      const auto& plan = original_.iterations->view.close_stages;
      std::size_t count = 0;
      for (const auto at : flow_.close_assignments) { count += at.has_value(); }
      for (const auto& coverage : plan.coverage) {
        count += plan.entries[coverage.owner.value].count;
      }
      original_.close_exception_stages.resize(count);
      std::size_t placed = 0;
      const auto check = [&](ControlId unit, ControlId owner, std::optional<analysis::OpId> entry) {
        const auto& range = plan.entries[owner.value];
        for (auto i = range.first; i < range.first + range.count; ++i) {
          const auto at = flow_.close_assignments[i];
          RequireMeaning(at.has_value() && placed < count, Error::kOperand);
          if (unit == owner) {
            origin_ = tree_.expressions[at->value].origin;
            Input(plan.assignments[i].source, Node<AssignmentExpr>(*at).value);
          }
          original_.close_exception_stages[placed++] = {unit, *at, entry};
        }
      };
      for (std::uint32_t i = 0; i < plan.before.size(); ++i) {
        if (const auto* site = original_.iterations->view.SourceStage(analysis::OpId{i}))
          check(site->unit, site->unit, analysis::OpId{i});
      }
      for (std::uint32_t i = 0; i < plan.transfers.size(); ++i) {
        if (plan.transfers[i]) check(ControlId{i}, ControlId{i}, {});
      }
      for (const auto& coverage : plan.coverage) {
        check(coverage.unit, coverage.owner, coverage.entry);
      }
      RequireMeaning(placed == count, Error::kOperand);
    }
  }
  void Arguments(const analysis::ValueOp& op, ArgumentRange arguments,
      std::uint32_t prefix, std::uint32_t count) {
    RequireMeaning(arguments.count == count && arguments.first <= tree_.arguments.size() &&
        count <= tree_.arguments.size() - arguments.first, Error::kOperand);
    for (std::uint32_t i = 0; i < count; ++i) {
      const analysis::UseId use{op.first_use.value + prefix + i};
      auto value = tree_.arguments[arguments.first + i];
      for (const auto root : evaluation_.argument_prefixes.For(use)) {
        const auto& expression = tree_.expressions[value.value];
        const auto* sequence = std::get_if<SequenceExpr>(&expression.expression);
        RequireMeaning(sequence && expression.origin.value == op.origin.value, Error::kOperand);
        const auto* saved = original_.definitions.Find(sequence->left);
        const auto* source = saved ? std::get_if<OriginalResultDefinition>(&saved->origin) : nullptr;
        RequireMeaning(flow_.expressions[root.value] == sequence->left ||
            (evaluation_.operations[root.value].temporary && source && source->operation == root), Error::kOperand);
        value = sequence->right;
      }
      Input(graph_.uses[use.value].operand, value, use);
    }
  }
  void SameReceiver(analysis::ValueId a, analysis::ValueId b) {
    if (a == b || InlineReceiverIdentity(graph_, evaluation_, a, b)) return;
    if (!receiver_identities_) {
      auto analyzed = analysis::AnalyzeValueIdentities(graph_);
      if (const auto* error = std::get_if<analysis::ValueSimplifyError>(&analyzed)) {
        if (*error == analysis::ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
        if (*error == analysis::ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
        throw Error::kOperand;
      }
      receiver_identities_ = std::get<analysis::ValueIdentities>(std::move(analyzed));
    }
    RequireMeaning(receiver_identities_->canonical[a.value] ==
        receiver_identities_->canonical[b.value], Error::kOperand);
  }
  // `o.m?.(...)`: the callee is the predicate snapshot of a member read whose
  // base is the receiver (same SSA identity, evaluated once by that read).
  // The callee symbol was checked by InputAt; the suppressed receiver occurrence
  // is recorded against the snapshot's own member base expression.
  void GuardedReceiver(const analysis::ValueOp& op, const analysis::ValueOperand& callee,
      const analysis::ValueOperand& receiver) {
    const auto resolved_callee = ResolveEvaluationOperand(evaluation_, callee);
    const auto resolved_receiver = ResolveEvaluationOperand(evaluation_, receiver);
    const auto* value = std::get_if<analysis::ValueId>(&resolved_callee);
    RequireMeaning(value != nullptr, Error::kOperand);
    const auto* result = std::get_if<analysis::OpResult>(&graph_.values[value->value].origin);
    RequireMeaning(result != nullptr, Error::kOperand);
    const auto& property = graph_.ops[result->op.value];
    RequireMeaning((analysis::IsValueOperation<analysis::ValueNamedRead>(property.operation) ||
        analysis::IsValueOperation<analysis::ValuePropertyRead>(property.operation)) &&
        property.life == analysis::ValueLife::kLive &&
        evaluation_.operations[result->op.value].kind == EvaluationKind::kPredicateSnapshot &&
        flow_.snapshots[result->op.value].has_value(), Error::kOperand);
    const auto base = ResolveEvaluationOperand(evaluation_, graph_.uses[property.first_use.value].operand);
    RequireMeaning(base.index() == resolved_receiver.index(), Error::kOperand);
    if (const auto* id = std::get_if<analysis::ValueId>(&resolved_receiver)) {
      const auto base_id = std::get<analysis::ValueId>(base);
      SameReceiver(base_id, *id);
    } else {
      const auto* left = std::get_if<analysis::SpecialValue>(&base);
      const auto* right = std::get_if<analysis::SpecialValue>(&resolved_receiver);
      RequireMeaning(left && right && *left == *right, Error::kOperand);
    }
    const auto expression = flow_.expressions[result->op.value];
    RequireMeaning(expression.has_value(), Error::kOperand);
    auto member_id = *expression;
    if (const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[member_id.value].expression))
      member_id = assignment->value;
    const auto& member = Node<MemberExpr>(member_id);
    // Verify the actual member-base subtree using the same operand proof as
    // ordinary references. SSA identity closes the suppressed receiver wire;
    // a producer-kind whitelist would reject already-proved copies and phis.
    const auto saved_origin = origin_;
    const auto saved_current = current_;
    origin_ = {property.origin.value}; current_ = result->op;
    Input(graph_.uses[property.first_use.value].operand, member.base, property.first_use);
    origin_ = saved_origin; current_ = saved_current;
    inputs_.Record(receiver, resolved_receiver, member.base,
                   analysis::UseId{op.first_use.value + 1});
  }
  void Receiver(const analysis::ValueOp& op, const CallExpr& call,
      const analysis::ValueOperand& callee, const analysis::ValueOperand& receiver) {
    // Derive the actual reference from executable syntax, independently of the
    // builder's CallPlan. Its base must represent the suppressed receiver use.
    const auto resolved_callee = ResolveEvaluationOperand(evaluation_, callee);
    const auto resolved_receiver = ResolveEvaluationOperand(evaluation_, receiver);
    const auto* value = std::get_if<analysis::ValueId>(&resolved_callee);
    RequireMeaning(value != nullptr, Error::kOperand);
    const auto* result = std::get_if<analysis::OpResult>(&graph_.values[value->value].origin);
    RequireMeaning(result != nullptr, Error::kOperand);
    const auto& property = graph_.ops[result->op.value];
    const auto& placement = evaluation_.operations[result->op.value];
    const auto* access = std::get_if<analysis::ValuePrivateField>(&property.operation);
    RequireMeaning(((access && access->action == analysis::PrivateFieldAction::kRead) ||
        analysis::IsValueOperation<analysis::ValueNamedRead>(property.operation) ||
        analysis::IsValueOperation<analysis::ValuePropertyRead>(property.operation)) &&
        property.life == analysis::ValueLife::kLive &&
        (placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kNestedLiteral) &&
        placement.consumer == op.first_use, Error::kOperand);
    const auto member_base = access ? Node<PrivateFieldExpr>(call.callee).receiver :
                                      Node<MemberExpr>(call.callee).base;
    // Availability belongs to the actual base occurrence. The explicit
    // receiver wire can name another SSA copy of the same selected value.
    const auto& base_operand = graph_.uses[property.first_use.value].operand;
    const auto base_value = ResolveEvaluationOperand(evaluation_, base_operand);
    if (const auto* id = std::get_if<analysis::ValueId>(&base_value)) {
      const auto& definition = graph_.values[id->value];
      if (const auto* producer = std::get_if<analysis::OpResult>(&definition.origin)) {
        // Recheck the actual evaluation at the base. A proved mutation
        // supplies its result here while the raw SSA value identifies the wire.
        const auto site = AssignmentProducer(evaluation_, property.first_use).value_or(producer->op);
        const auto& base = evaluation_.operations[site.value];
        RequireMeaning((evaluation_.for_of && evaluation_.for_of->bindings[id->value]) ||
            (evaluation_.for_in && id->value < evaluation_.for_in->values.size() && evaluation_.for_in->values[id->value] &&
             evaluation_.for_in->values[id->value]->role == ForInRole::kNextResult) ||
            ((base.kind == EvaluationKind::kRoot || base.kind == EvaluationKind::kPredicateSnapshot) &&
                (flow_.snapshots[site.value].has_value() || flow_.receivers[site.value] != ReceiverValue::kNone)) ||
            ((base.kind == EvaluationKind::kInline || base.kind == EvaluationKind::kNestedLiteral) && base.consumer == property.first_use) ||
            // A saved selection's copy: the base reads the same saved symbol.
            (SavedTransport(graph_, evaluation_, *id) && flow_.phis[SavedTransport(graph_, evaluation_, *id)->value]), Error::kOperand);
      } else if (std::holds_alternative<analysis::PhiDefinition>(definition.origin)) {
        const auto selected = id->value < evaluation_.logical_values.size() ?
            evaluation_.logical_values[id->value] : std::nullopt;
        // The same reference can read a saved phi or evaluate its certified
        // selection at the member's base. Operand() checks the actual tree
        // below, and the explicit receiver still needs the same SSA identity.
        RequireMeaning((id->value < flow_.phis.size() && flow_.phis[id->value]) ||
            (selected && evaluation_.operations[selected->value].kind == EvaluationKind::kLogicalValue &&
             evaluation_.operations[selected->value].consumer == property.first_use), Error::kOperand);
      } else RequireMeaning(std::holds_alternative<analysis::EntryDefinition>(definition.origin), Error::kOperand);
    }
    const auto saved_origin = origin_;
    const auto saved_current = current_;
    origin_ = {property.origin.value};
    current_ = result->op;
    // Fresh evaluation owns availability/order. The native Reference evaluates
    // its base once at the property occurrence; its suppressed receiver is that
    // same identity, including a retained assignment at this exact occurrence.
    // Independently derive equality from SSA equations, without rewriting
    // either source binding. Validate the actual base subtree; retain the raw
    // suppressed receiver occurrence for final source-flow correspondence.
    if (const auto* a = std::get_if<analysis::ValueId>(&base_value)) {
      const auto* b = std::get_if<analysis::ValueId>(&resolved_receiver);
      RequireMeaning(b != nullptr, Error::kOperand);
      SameReceiver(*a, *b);
      Input(base_operand, member_base, property.first_use);
    } else {
      // Literal receiver correspondence is checked against the actual subtree.
      Input(receiver, member_base, property.first_use);
    }
    // A member Reference retains this single evaluated base as its receiver.
    // Preserve the suppressed raw receiver occurrence too; it is not a second
    // source read and must not borrow the invocation's later Before point.
    inputs_.Record(receiver, resolved_receiver, member_base,
                   analysis::UseId{op.first_use.value + 1});
    origin_ = saved_origin;
    current_ = saved_current;
  }
  template <class T> const T& Node(ExprId id) const {
    RequireMeaning(id.value < tree_.expressions.size(), Error::kOperand);
    const auto* value = std::get_if<T>(&tree_.expressions[id.value].expression);
    RequireMeaning(value != nullptr, Error::kOperator);
    return *value;
  }
  template <class T> const T& Literal(ExprId id) const {
    const auto* value = std::get_if<T>(&Node<TreeLiteral>(id));
    RequireMeaning(value != nullptr, Error::kOperand);
    return *value;
  }
  void LeafOrigin(ExprId id) const {
    const auto origin = tree_.expressions[id.value].origin;
    const auto predicate = !flow_.branch_predicates.empty() ? flow_.branch_predicates[current_.value] : std::nullopt;
    // Identity lowering combines provenance on its checked execution root,
    // including a scalar predicate retained inside a conditional expression.
    // The origin pass independently proves every retained operation's membership.
    RequireMeaning(origin == origin_ ||
        (input_position_ == InputPosition::kOperand && (flow_.expressions[current_.value] == id || predicate == id) &&
         std::holds_alternative<CombinedOrigin>(tree_.origins[origin.value])), Error::kOrigin);
  }
  void InputAt(std::uint32_t ordinal, ExprId expression) {
    // Carry the actual occurrence through scalar/argument lowering. A value
    // alone cannot distinguish the saving use from later private-slot reads.
    const analysis::UseId use{graph_.ops[current_.value].first_use.value + ordinal};
    Input(graph_.uses[use.value].operand, expression, use);
  }
  void Input(const analysis::ValueOperand& operand, ExprId expression, std::optional<analysis::UseId> occurrence = {}) {
    if (!flow_.staged_values.empty() && flow_.staged_values[expression.value]) expression = *flow_.staged_values[expression.value];
    if (occurrence) if (const auto assignment = AssignmentProducer(evaluation_, *occurrence)) {
      const auto& use = graph_.uses[occurrence->value];
      RequireMeaning((input_position_ != InputPosition::kEdgeCopy || (std::holds_alternative<analysis::ValueId>(use.owner) &&
          use.role == analysis::OperandRole::kPhiInput && use.incoming &&
          std::holds_alternative<analysis::EdgeId>(*use.incoming))) &&
          flow_.expressions[assignment->value] == expression, Error::kOperand);
      // The assignment's own operand check verifies its reference and RHS.
      // The evaluation proof binds that RHS to this exact consuming use.
      // Retain it like other operands so a later store can verify its input.
      inputs_.Record(use.operand, ResolveEvaluationOperand(evaluation_, use.operand), expression, occurrence);
      return;
    }
    const auto resolved = source_operands_.Resolve(operand);
    if (const auto* value = std::get_if<analysis::ValueId>(&resolved);
        value && evaluation_.for_in && evaluation_.for_in->values[value->value]) {
      const auto member = *evaluation_.for_in->values[value->value];
      RequireMeaning(member.role == ForInRole::kNextResult && member.loop < original_.enumerations.size(), Error::kOperand);
      const auto& native = original_.enumerations[member.loop];
      RequireMeaning(Node<SymbolExpr>(expression).symbol == native.key, Error::kOperand);
      LeafOrigin(expression);
      // Raw next-result is not a language expression. This source read denotes
      // only the edge-qualified successful key definition.
      if (occurrence) {
        if (original_.enumeration_inputs.size() == original_.enumeration_inputs.capacity()) {
          const auto old = original_.enumeration_inputs.capacity();
          const auto next = old ? old * 2 : 1;
          RequireMeaning(next > old, Error::kResourceLimit);
          original_.enumeration_inputs.reserve(next);
        }
        original_.enumeration_inputs.push_back({member.loop,*occurrence,expression});
      }
      return;
    }
    if(const auto* value=std::get_if<analysis::ValueId>(&resolved);value && original_.iterations && (original_.iterations->values[value->value] || original_.iterations->binding_values[value->value])) {
      auto& native=*original_.iterations;const auto member=native.binding_values[value->value]
          ? ForOfMember{*native.binding_values[value->value],ForOfRole::kValue} : *native.values[value->value];
      RequireMeaning(member.role==ForOfRole::kValue && member.protocol.value<native.statements.size(),Error::kOperand);
      const auto& syntax=std::get<ForOfStmt>(tree_.statements[native.statements[member.protocol.value].value].statement);
      RequireMeaning(Node<SymbolExpr>(expression).symbol==syntax.target,Error::kOperand);LeafOrigin(expression);
      if(occurrence) {
        if(native.inputs.size()==native.inputs.capacity()) {
          const auto old=native.inputs.capacity(),next=old?old*2:1;RequireMeaning(next>old,Error::kResourceLimit);
          native.inputs.reserve(next);
        }
        native.inputs.push_back({member.protocol,*occurrence,expression});
      }
      return;
    }
    std::visit([&](const auto& value) {
      using T = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<T, analysis::ValueId>) {
        const auto& definition = graph_.values[value.value];
        if (const auto* entry = std::get_if<analysis::EntryDefinition>(&definition.origin)) {
          LeafOrigin(expression);
          if (const auto failure = CheckTreeEntryOperand(tree_, *entry, definition.domain,
                  tree_.expressions[expression.value].expression)) throw *failure;
          return;
        }
        if (std::holds_alternative<analysis::PhiDefinition>(definition.origin)) {
          if (!evaluation_.logical_values.empty() && evaluation_.logical_values[value.value] && SavedSelection(evaluation_, value)) {
            const auto branch = *evaluation_.logical_values[value.value];
            RequireMeaning(value.value < flow_.phis.size() && flow_.phis[value.value], Error::kOperand);
            if (evaluation_.operations[branch.value].consumer == occurrence) {
              RequireMeaning(input_position_ != InputPosition::kEdgeCopy, Error::kOperand);
              const auto& save = Node<AssignmentExpr>(expression);
              const auto* target = std::get_if<SymbolTarget>(&save.target);
              RequireMeaning(target && target->symbol == *flow_.phis[value.value] &&
                  save.value == flow_.expressions[branch.value], Error::kOperand);
              return;
            }
            LeafOrigin(expression);
            RequireMeaning(Node<SymbolExpr>(expression).symbol == *flow_.phis[value.value], Error::kOperand);
            return;
          }
          if (!evaluation_.logical_values.empty() && evaluation_.logical_values[value.value]) {
            const auto branch = *evaluation_.logical_values[value.value];
            RequireMeaning((input_position_ != InputPosition::kEdgeCopy || (occurrence && evaluation_.operations[branch.value].consumer == occurrence)) &&
                flow_.expressions[branch.value] == expression, Error::kOperand);
            return;
          }
          LeafOrigin(expression);
          RequireMeaning(value.value < flow_.phis.size() && flow_.phis[value.value] &&
              Node<SymbolExpr>(expression).symbol == *flow_.phis[value.value], Error::kOperand);
          return;
        }
        if (std::holds_alternative<analysis::CatchDefinition>(definition.origin)) {
          LeafOrigin(expression);
          RequireMeaning(value.value < flow_.catch_parameters.size() && flow_.catch_parameters[value.value] &&
              Node<SymbolExpr>(expression).symbol == *flow_.catch_parameters[value.value], Error::kOperand);
          return;
        }
        const auto* result = std::get_if<analysis::OpResult>(&definition.origin);
        RequireMeaning(result != nullptr, Error::kOperand);
        if (const auto saved = SavedTransport(graph_, evaluation_, value);
            saved && occurrence != evaluation_.phase_transports[result->op.value]) {
          // Evaluation replay proved every remaining read follows the save
          // at its own source position, including reads on incoming edges.
          // Only the exact consumer may execute the assignment expression.
          LeafOrigin(expression);
          RequireMeaning(saved->value < flow_.phis.size() && flow_.phis[saved->value] &&
              Node<SymbolExpr>(expression).symbol == *flow_.phis[saved->value], Error::kOperand);
          return;
        }
        const auto& placement = evaluation_.operations[result->op.value];
        const auto receiver = flow_.receivers[result->op.value];
        if (receiver != ReceiverValue::kNone) {
          const auto shape = DescribeEvaluation(graph_.ops[result->op.value].operation);
          RequireMeaning(shape && shape->receiver == receiver && definition.domain.IsLanguage() &&
              (receiver != ReceiverValue::kInitialized || tree_.callable == CallableKind::kDerivedConstructor),
              Error::kOperand);
          if (placement.kind == EvaluationKind::kPredicateSnapshot && placement.consumer == occurrence) {
            RequireMeaning(input_position_ != InputPosition::kEdgeCopy && flow_.expressions[result->op.value] == expression, Error::kOperand);
          } else {
            LeafOrigin(expression);
            if (const auto failure = CheckTreeReceiverOperand(tree_.owner,
                    tree_.expressions[expression.value].expression)) throw *failure;
          }
          return;
        }
        if (placement.kind == EvaluationKind::kPredicateSnapshot && placement.consumer &&
            occurrence == placement.consumer) {
          // The eager consumer receives the owned expression at the exact
          // occurrence. A stable invocation binding needs no extra assignment;
          // all other uses still read that same independently checked identity.
          RequireMeaning(input_position_ != InputPosition::kEdgeCopy && flow_.snapshots[result->op.value], Error::kOperand);
          if (flow_.expressions[result->op.value] == expression) {
            const auto symbol = Node<SymbolExpr>(expression).symbol;
            const auto kind = tree_.symbols[symbol.value].kind;
            RequireMeaning(symbol == *flow_.snapshots[result->op.value] &&
                (kind == BindingKind::kParameter || kind == BindingKind::kFunctionSelf), Error::kOperand);
            return;
          }
          const auto& assignment = Node<AssignmentExpr>(expression);
          const auto* target = std::get_if<SymbolTarget>(&assignment.target);
          // The snapshot saves the value of any independently verified normal-
          // result checkpoint envelope. Compare its certified raw RHS; never
          // peel arbitrary assignment syntax or discard its private-slot proof.
          auto saved_value = assignment.value;
          if (!flow_.staged_values.empty() && flow_.staged_values[saved_value.value])
            saved_value = *flow_.staged_values[saved_value.value];
          RequireMeaning(target && target->symbol == *flow_.snapshots[result->op.value] &&
              saved_value == flow_.expressions[result->op.value], Error::kOperand);
          return;
        }
        if (placement.kind == EvaluationKind::kPostfixUpdate) {
          // `i++`'s new value: the scratch its ToNumeric `($u = i, $u++)`
          // incremented. Only that update writes the scratch (NumericUpdates).
          const auto source = PostfixSource(graph_, evaluation_, result->op);
          RequireMeaning(source && flow_.expressions[source->value], Error::kOperand);
          const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[flow_.expressions[source->value]->value].expression);
          const auto* save = sequence ? std::get_if<AssignmentExpr>(&tree_.expressions[sequence->left.value].expression) : nullptr;
          const auto* target = save ? std::get_if<SymbolTarget>(&save->target) : nullptr;
          LeafOrigin(expression);
          RequireMeaning(target && Node<SymbolExpr>(expression).symbol == target->symbol, Error::kOperand);
          return;
        }
        if (evaluation_.operations[result->op.value].kind == EvaluationKind::kNestedLiteral) {
          RequireMeaning(flow_.expressions[result->op.value] == expression, Error::kOperand);
          return;
        }
        if (evaluation_.operations[result->op.value].kind == EvaluationKind::kLogicalLeft) {
          // Fresh flow selected the predicate/keep edge as one native LHS.
          // Both original observations must name that exact owned expression.
          RequireMeaning(flow_.expressions[result->op.value] == expression, Error::kOperand);
        } else if (evaluation_.operations[result->op.value].kind == EvaluationKind::kPhiInput) {
          RequireMeaning(input_position_ != InputPosition::kOperand && flow_.expressions[result->op.value] == expression, Error::kOperand);
        } else if (evaluation_.operations[result->op.value].kind == EvaluationKind::kInline) {
          RequireMeaning(input_position_ != InputPosition::kEdgeCopy && flow_.expressions[result->op.value] == expression, Error::kOperand);
        } else {
          LeafOrigin(expression);
          RequireMeaning(flow_.snapshots[result->op.value].has_value() &&
              Node<SymbolExpr>(expression).symbol == *flow_.snapshots[result->op.value], Error::kOperand);
        }
      } else if constexpr (std::is_same_v<T, analysis::IntegerLiteral>) {
        LeafOrigin(expression);
        RequireMeaning(Literal<IntegerLiteral>(expression).value == value.value, Error::kOperand);
      } else if constexpr (std::is_same_v<T, analysis::Float64Bits>) {
        LeafOrigin(expression);
        RequireMeaning(Literal<NumberLiteral>(expression).bits == value.value, Error::kOperand);
      } else {
        static_assert(std::is_same_v<T, analysis::SpecialValue>);
        LeafOrigin(expression);
        using S = analysis::SpecialValue;
        switch (value) {
          case S::kUndefined: static_cast<void>(Literal<UndefinedLiteral>(expression)); break;
          case S::kNull: static_cast<void>(Literal<NullLiteral>(expression)); break;
          case S::kTrue: RequireMeaning(Literal<BooleanLiteral>(expression).value, Error::kOperand); break;
          case S::kFalse: RequireMeaning(!Literal<BooleanLiteral>(expression).value, Error::kOperand); break;
          case S::kNaN:
            RequireMeaning(Literal<NumberLiteral>(expression).bits ==
                std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN()), Error::kOperand); break;
          case S::kInfinity:
            RequireMeaning(Literal<NumberLiteral>(expression).bits ==
                std::bit_cast<std::uint64_t>(std::numeric_limits<double>::infinity()), Error::kOperand); break;
        }
      }
    }, resolved);
    inputs_.Record(operand, resolved, expression, occurrence);
  }
  void BufferedLiteral(const ConstantPropertyValue& value, ExprId actual) {
    const auto* literal = std::get_if<TreeLiteral>(&value);
    RequireMeaning(literal != nullptr, Error::kConstant);
    BufferedLiteral(*literal, actual);
  }
  void BufferedLiteral(const TreeLiteral& expected, ExprId expression) {
    LeafOrigin(expression);
    std::visit([&](const auto& value) {
      using T = std::decay_t<decltype(value)>;
      const auto& actual = Literal<T>(expression);
      if constexpr (std::is_same_v<T, NullLiteral>) return;
      else if constexpr (std::is_same_v<T, UndefinedLiteral>) throw Error::kConstant;
      else if constexpr (std::is_same_v<T, NumberLiteral>) RequireMeaning(actual.bits == value.bits, Error::kConstant);
      else if constexpr (std::is_same_v<T, TextId>)
        RequireMeaning(value.value < constants_.text_count && actual == value, Error::kConstant);
      else RequireMeaning(actual.value == value.value, Error::kConstant);
    }, expected);
  }
  void Named(const MemberKey& key, const ExpressionConstant& constant) const {
    const auto* name = std::get_if<NameId>(&key);
    const auto* expected = std::get_if<NameId>(&constant);
    RequireMeaning(name && expected && expected->value < constants_.name_count && *name == *expected, Error::kConstant);
  }
  void StagedLiteralAssignment(ExprId expression, std::size_t operation) {
    const auto& assignment = Node<AssignmentExpr>(expression);
    const auto* member = std::get_if<MemberTarget>(&assignment.target);
    RequireMeaning(member && assignment.lookup == analysis::PropertyLookup::kObject, Error::kOperand);
    Named(member->key, constants_.operations[operation]);
    InputAt(0, member->base);
    InputAt(1, assignment.value);
    original_.operations[operation].intrinsic_expression = expression;
  }
  const BinaryExpr& Compare(ExprId expression, analysis::BinaryOperator operation) const {
    const auto& binary = Node<BinaryExpr>(expression);
    RequireMeaning(binary.operation == operation, Error::kOperator);
    LeafOrigin(expression);
    return binary;
  }
  const LogicalExpr& Logical(ExprId expression, TreeLogical operation) const {
    const auto& logical = Node<LogicalExpr>(expression);
    RequireMeaning(logical.operation == operation, Error::kOperator);
    LeafOrigin(expression);
    return logical;
  }
  ExprId UnaryInput(ExprId expression, TreeUnary operation) const {
    const auto& unary = Node<UnaryExpr>(expression);
    RequireMeaning(unary.operation == operation, Error::kOperator);
    LeafOrigin(expression);
    return unary.operand;
  }
  void IntegerInput(const analysis::ValueOperand& operand, ExprId expression, std::optional<analysis::UseId> occurrence = {}) {
    if (!ErasableNaN(operand)) { Input(operand, expression, occurrence); return; }
    LeafOrigin(expression);
    RequireMeaning(Literal<NumberLiteral>(expression).bits == CanonicalNaNBits(), Error::kOperand);
    inputs_.Record(operand, ResolveEvaluationOperand(evaluation_, operand), expression, occurrence);
  }
  std::optional<ExprId> Unary(analysis::UnaryOperator operation, const analysis::ValueOperand& operand, ExprId expression) {
    const auto occurrence = graph_.ops[current_.value].first_use;
    using U = analysis::UnaryOperator;
    switch (operation) {
      case U::kTemplateObject: throw Error::kUnsupportedOperation;
      case U::kToPropertyKey: {
        const auto* key = class_keys_ ? class_keys_->Conversion(current_) : nullptr;
        const bool native = key && class_keys_->Timing(key->creation, constants_.destination) != ClassKeyTiming::kSaved;
        RequireMeaning(key || IsSavedClassKey(graph_, current_), Error::kUnsupportedOperation);
        Input(operand, UnaryInput(expression, native ? TreeUnary::kClassKey : TreeUnary::kSavedPropertyKey), occurrence);
        return expression;
      }
      case U::kLegacyNegate:
        RequireMeaning(LegacyNegationEvaluation(graph_, operand, kSourceArithmetic), Error::kOperator);
        Input(operand, UnaryInput(expression, TreeUnary::kNegate), occurrence); return expression;
      case U::kNegate: Input(operand, UnaryInput(expression, TreeUnary::kNegate), occurrence); return expression;
      case U::kBitNot: IntegerInput(operand, UnaryInput(expression, TreeUnary::kBitNot), occurrence); return expression;
      case U::kLogicalNot: Input(operand, UnaryInput(expression, TreeUnary::kNot), occurrence); return expression;
      case U::kTypeOf: Input(operand, UnaryInput(expression, TreeUnary::kTypeof), occurrence); return expression;
      case U::kToNumber: Input(operand, UnaryInput(expression, TreeUnary::kPlus), occurrence); return expression;
      case U::kToBoolean:
        if (BooleanEvaluation(graph_, operand)) { Input(operand, expression, occurrence); return {}; }
        Input(operand, UnaryInput(UnaryInput(expression, TreeUnary::kNot), TreeUnary::kNot), occurrence); return expression;
      case U::kFalseOrZero:
      case U::kTrueOrNonzeroNumber:
        if (BooleanEvaluation(graph_, operand)) {
          Input(operand, operation == U::kFalseOrZero ? UnaryInput(expression, TreeUnary::kNot) : expression, occurrence);
          return {};
        }
        Predicate(operation, operand, expression); return {};
      case U::kToNumeric:
        if (const auto cell = AbsorbedCellPostfix(graph_, evaluation_, current_)) {
          // Native `x++`: the cell's own load and store reference this one
          // update of its binding, in the absorbed operations' direction.
          const auto& update = Node<UpdateExpr>(expression); LeafOrigin(expression);
          const auto conversion = current_;
          current_ = cell->load; const auto read = CellSymbol(expression, CellAccessKind::kLoad);
          current_ = cell->store; const auto write = CellSymbol(expression, CellAccessKind::kStore);
          current_ = conversion;
          const bool decrement = std::get<analysis::ValueUnary>(graph_.ops[cell->update.value].operation).op == U::kDecrement;
          RequireMeaning(read == write && update.symbol == read && update.result == UpdateResult::kPostfix &&
              (update.direction == UpdateDirection::kDecrement) == decrement, Error::kOperator);
          return expression;
        }
        if (NumberEvaluation(graph_, operand) && !PostfixUpdateOf(graph_, evaluation_, current_)) {
          Input(operand, expression, occurrence);
          original_.operations[current_.value].evidence.Edit().number_identity=OriginalNumberIdentity{occurrence,expression};
          return {};
        }

        [[fallthrough]];
      case U::kIncrement: case U::kDecrement: {
        const auto& sequence = Node<SequenceExpr>(expression); LeafOrigin(expression);
        const auto& save = Node<AssignmentExpr>(sequence.left); LeafOrigin(sequence.left);
        const auto* target = std::get_if<SymbolTarget>(&save.target);
        const auto& update = Node<UpdateExpr>(sequence.right); LeafOrigin(sequence.right);
        // A postfix source's scratch moves in its update's direction.
        auto direction = operation;
        if (operation == U::kToNumeric)
          if (const auto postfix = PostfixUpdateOf(graph_, evaluation_, current_))
            direction = std::get<analysis::ValueUnary>(graph_.ops[postfix->value].operation).op;
        RequireMeaning(target && target->symbol == update.symbol &&
            update.result == (operation == U::kToNumeric ? UpdateResult::kPostfix : UpdateResult::kPrefix) &&
            update.direction == (direction == U::kDecrement ? UpdateDirection::kDecrement : UpdateDirection::kIncrement), Error::kOperator);
        Input(operand, save.value, occurrence);
        // The verified save carries the captured raw input. Conversion/update
        // effects belong to the native action, not this save or its GetValue.
        Save(sequence.left,target->symbol,save.value,operand);
        if (operation == U::kToNumeric)
          if (const auto postfix = PostfixUpdateOf(graph_, evaluation_, current_)) {
            const auto consumer = evaluation_.operations[current_.value].consumer;
            RequireMeaning(consumer && std::holds_alternative<analysis::OpId>(graph_.uses[consumer->value].owner), Error::kOperator);
            const auto owner = std::get<analysis::OpId>(graph_.uses[consumer->value].owner);
            const bool local = graph_.ops[owner.value].block == graph_.ops[postfix->value].block;
            original_.numeric_updates.push_back({current_,*postfix,sequence.right,update,
                !local || evaluation_.flow == EvaluationFlow::kPhased ? NumericReadOrder::kSourceWriteback :
                    NumericReadOrder::kOriginalSchedule});
            original_.operations[current_.value].completion=OriginalCompletionBoundary::kIntrinsicAction;
            original_.operations[postfix->value].completion=OriginalCompletionBoundary::kIntrinsicAction;
            // A staged write has an independently checked scratch read for
            // the new value, whose Commit is the native action's writeback.
            original_.operations[postfix->value].result_expression = flow_.expressions[postfix->value];
          }
        return sequence.right;
      }
    }
    throw Error::kUnsupportedOperation;
  }
  template<class Site>
  void Store(Site site,SymbolId binding,ExprId input,const analysis::ValueOperand& operand) {
    Save(site,binding,input,operand);
    auto& operation=original_.operations[current_.value];
    RequireMeaning(!operation.write,Error::kOperand);operation.write=OriginalWriteSite{site};
  }
  template<class Site>
  void Save(Site site,SymbolId binding,ExprId input,const analysis::ValueOperand& operand) {
    // Operand verification owns this value-to-binding correspondence once.
    // Storage lifetime and success-only publication remain native flow facts.
    auto& definitions=[&]() -> auto& {
      if constexpr(std::is_same_v<Site,ExprId>)return original_.definitions;
      else {static_assert(std::is_same_v<Site,StmtId>);return original_.declarations;}
    }();
    RequireMeaning(site.value<definitions.size()&&!definitions.Find(site),Error::kOperand);
    definitions.Store(site, {OriginalSavedDefinition{operand,current_},binding,input});
  }
  void Predicate(analysis::UnaryOperator operation, const analysis::ValueOperand& operand, ExprId expression) {
    using B = analysis::BinaryOperator;
    const bool positive = operation == analysis::UnaryOperator::kTrueOrNonzeroNumber;
    const auto& disjunction = Logical(expression, TreeLogical::kOr);
    const auto& boolean = Compare(disjunction.left, B::kStrictEqual);
    Input(operand, boolean.left);
    LeafOrigin(boolean.right);
    RequireMeaning(Literal<BooleanLiteral>(boolean.right).value == positive, Error::kOperand);
    if (!positive) {
      const auto& zero = Compare(disjunction.right, B::kStrictEqual);
      Input(operand, zero.left);
      LeafOrigin(zero.right);
      RequireMeaning(Literal<IntegerLiteral>(zero.right).value == 0, Error::kOperand);
      return;
    }
    const auto& conjunction = Logical(disjunction.right, TreeLogical::kAnd);
    const auto& type = Compare(conjunction.left, B::kStrictEqual);
    Input(operand, UnaryInput(type.left, TreeUnary::kTypeof));
    LeafOrigin(type.right);
    RequireMeaning(constants_.number_type_text && Literal<TextId>(type.right) == *constants_.number_type_text,
                   Error::kConstant);
    const auto& nonzero = Compare(conjunction.right, B::kStrictNotEqual);
    Input(operand, nonzero.left);
    LeafOrigin(nonzero.right);
    RequireMeaning(Literal<IntegerLiteral>(nonzero.right).value == 0, Error::kOperand);
  }

  const analysis::ValueProgram& graph_;
  const EvaluationPlan& evaluation_;
  SourceOperands source_operands_{graph_, evaluation_};
  const FunctionTree& tree_;
  const TreeFlow& flow_;
  ExpressionConstants constants_;
  OriginalFlow& original_;
  OriginalInputBuilder& inputs_;
  std::span<const analysis::UseId> super_receivers_;
  analysis::OpId current_;
  TreeOriginId origin_;
  InputPosition input_position_ = InputPosition::kOperand;
  std::optional<analysis::ValueIdentities> receiver_identities_;
  std::optional<ClassKeyOperands> class_keys_;
};
}  // namespace

void CheckTreeOperands(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    const TreeFlow& flow, ExpressionConstants constants, OriginalFlow& original, const ForOfEvaluationInput* iteration) {
  if(iteration && iteration->control.single_pass) {
    auto checked=VerifySinglePassScopes(iteration->body,graph,iteration->input,iteration->regions,
        iteration->control,iteration->ownership,*iteration->control.single_pass);
    if(const auto* f=std::get_if<SinglePassFailure>(&checked))throw f->kind==SinglePassError::kResourceLimit?TreeStructureError::kResourceLimit:f->kind==SinglePassError::kWorkLimit?TreeStructureError::kWorkLimit:TreeStructureError::kOwnership;
  }
  if (iteration && iteration->control.continuations) {
    auto checked = VerifyIteratorContinuations(iteration->body, graph, iteration->input,
        iteration->regions, iteration->ownership, *iteration->control.continuations);
    if (const auto* f = std::get_if<ForOfPlacementFailure>(&checked))
      throw f->kind == ForOfPlacementError::kResourceLimit ? TreeStructureError::kResourceLimit :
          f->kind == ForOfPlacementError::kWorkLimit ? TreeStructureError::kWorkLimit : TreeStructureError::kOwnership;
  }
  // The flow check already verified the immutable graph and tree input.
  OriginalInputBuilder inputs(original);
  OperandCheck(graph, evaluation, tree, flow, constants, original, inputs).Run();
  inputs.Finish();
  std::sort(original.super_receivers.begin(), original.super_receivers.end(), [&](const auto& a, const auto& b) {
    return a.property < b.property;
  });
}
}  // namespace abcd::source
