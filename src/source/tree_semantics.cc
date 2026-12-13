// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include <limits>
#include "method_performance.h"
#include "tree_semantics.h"
#include "admitted_tree_environments.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>


#include "../analysis/value_phi.h"
#include "class_initialization_ports.h"
#include "completion_ports.h"
#include "environment_renewal_binding.h"
#include "iterator_continuation.h"
#include "exception_tree.h"
#include "original_flow.h"
#include "parameter_expression_tree.h"
#include "phased_parameter_defaults.h"
#include "recovery_scratch.h"
#include "tree_correspondence.h"

namespace abcd::source {
namespace {
void RetainCarriedBindings(const EvaluationPlan& evaluation, TreeFlow& flow,
                           OriginalFlow& original) {
  if (flow.carried_declarations.empty() && flow.guarded_local_slots.empty()) return;
  RequireTree(original.cells && flow.carried_accesses.size() == original.operations.size() &&
      original.carried_accesses.size() == original.operations.size(), TreeStructureError::kOwnership);
  for (std::size_t i = 0; i < flow.carried_accesses.size(); ++i) {
    const auto& access = flow.carried_accesses[i];
    if (!access) continue;
    RequireTree(access->cell.value < original.cells->bindings.size(), TreeStructureError::kOwnership);
    if (!std::holds_alternative<analysis::EnvironmentId>(
        original.cells->bindings[access->cell.value].storage.environment)) continue;
    auto& operation = original.operations[i];
    if (access->kind == CarriedAccessKind::kGuard) {
      RequireTree(operation.initialized_guard && access->load == operation.initialized_guard->load &&
          !operation.expression, TreeStructureError::kOwnership);
      continue;
    }
    if (access->kind == CarriedAccessKind::kLoad &&
        evaluation.operations[i].kind == EvaluationKind::kElidedPure) {
      RequireTree(!operation.expression && !original.carried_accesses[i], TreeStructureError::kOwnership);
      operation.elided_carried_load = true;
      continue;
    }
    RequireTree(operation.expression && !original.carried_accesses[i], TreeStructureError::kOwnership);
    auto binding = original.cells->bindings[access->cell.value].binding;
    if (access->UsesPending()) {
      const auto* slot = FindCarriedSlot(flow.carried_declarations, access->cell);
      RequireTree(slot != nullptr, TreeStructureError::kOwnership);
      binding = slot->pending;
    }
    OriginalCarriedAccessKind kind;
    switch (access->kind) {
      case CarriedAccessKind::kLoad: kind = OriginalCarriedAccessKind::kLoad; break;
      case CarriedAccessKind::kStore: kind = OriginalCarriedAccessKind::kStore; break;
      case CarriedAccessKind::kSnapshot: kind = OriginalCarriedAccessKind::kSnapshot; break;
      case CarriedAccessKind::kRestore: kind = OriginalCarriedAccessKind::kRestore; break;
      case CarriedAccessKind::kGuard: throw TreeStructureError::kOwnership;
    }
    original.carried_accesses[i] = OriginalCarriedAccess{
        kind, access->cell, *operation.expression, binding, {}, {}, access->pending};
  }
  // Retain only after independent syntax, placement and operand checks.
  original.carried_slots = std::move(flow.carried_declarations);
  original.carried_seeds = std::move(flow.carried_seeds);
  original.guarded_local_slots = std::move(flow.guarded_local_slots);
}

std::variant<TreeSemantics, TreeSemanticError> VerifySemantics(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    ExpressionConstants constants,
    const ExceptionTreeInput* exceptions,
    TreeControlCheck control_check, TreeSemanticFailure* failure, TreeAssemblyFacts* assembly,
    const analysis::ValueEnvironments* admitted_environments) {
  if (failure) *failure = {};
  using Error = TreeSemanticError;
  try {
    if (admitted_environments && (!evaluation.cells ||
        evaluation.cells->environments.get() != admitted_environments)) return Error::kOperand;
    if (tree.generator_invocation_end != (exceptions ? exceptions->generator_invocation_end : std::nullopt) ||
        tree.generator_invocation_end != evaluation.invocation_end ||
        tree.ark_async_generator_return != (exceptions && exceptions->ark_async_generator_return))
      return Error::kOperand;
    TreeCensusFailure census;
    const auto* carried = constants.carried_cells ? &*constants.carried_cells : nullptr;
    auto checked_flow = exceptions
        ? VerifyExceptionTreeFlow(graph, *exceptions, evaluation, tree, control_check,
              failure ? &failure->location : nullptr, &census, carried, assembly)
        : VerifyTreeFlow(graph, control, evaluation, tree,
              failure ? &failure->location : nullptr, &census, carried, control_check, assembly);
    auto* flow = std::get_if<TreeFlow>(&checked_flow);
    if (!flow) {
      const auto error = std::get<TreeFlowError>(checked_flow);
      if (failure) { failure->cause = error; if (census.kind != TreeCensusError::kNone) failure->census = census; }
      if (error == TreeFlowError::kResourceLimit) return Error::kResourceLimit;
      if (error == TreeFlowError::kWorkLimit) return Error::kWorkLimit;
      return Error::kFlow;
    }
    VerifyPhasedDefaultBindings(tree, evaluation.cells ? &evaluation.cells->cells : nullptr, flow->cells);
    auto original=RetainOriginalFlow(graph,tree,*flow);
    if (tree.parameter_expressions) {
      VerifyParameterExpressionTree(tree);
      original->parameter_expressions = tree.parameter_expressions;
    }
    if (evaluation.for_of) {
      RequireTree(flow->for_of.has_value(),TreeStructureError::kOwnership);
      original->iterations.Emplace(); auto& retained=*original->iterations;
      retained.view=std::move(flow->for_of->view);
      if(retained.view.single_pass) {
        RequireTree(exceptions && exceptions->for_of,TreeStructureError::kOwnership);
        const auto& source=*exceptions->for_of;
        auto expected=RebuildSinglePassScopes(source.body,graph,source.input,source.regions,
            source.control,source.ownership,retained.view.single_pass->activation);
        if(const auto* f=std::get_if<SinglePassFailure>(&expected))throw f->kind==SinglePassError::kResourceLimit?TreeStructureError::kResourceLimit:f->kind==SinglePassError::kWorkLimit?TreeStructureError::kWorkLimit:TreeStructureError::kOwnership;
        auto facts=std::get<SinglePassScopes>(std::move(expected));
        std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
        retained.single_pass_facts=std::make_shared<const SinglePassScopes>(std::move(facts));
      }
      if (retained.view.continuations) {
        RequireTree(exceptions && exceptions->for_of,TreeStructureError::kOwnership);
        retained.continuation_facts.emplace();
        RetainIteratorContinuationFacts(exceptions->regions,exceptions->for_of->ownership,
            *retained.view.continuations,*retained.continuation_facts);
      }
      retained.statements=std::move(flow->for_of->statements);
      retained.closes=std::move(flow->for_of->closes);
      retained.enclosing_transfers=std::move(flow->for_of->enclosing_transfers);
      retained.retained_returns=std::move(flow->for_of->retained_returns);
      retained.break_scopes=std::move(flow->for_of->break_scopes);
      const auto copy=[&](auto& to,const auto& from){to.resize(from.size());std::copy(from.begin(),from.end(),to.begin());};
      RequireTree(exceptions&&exceptions->for_of,TreeStructureError::kOwnership);
      auto& members = retained.raw_close_members;
      members.resize(exceptions->input.flow.nodes.size());
      for(const auto& region:exceptions->for_of->ownership.Summary().regions)for(const auto& member:region.members){
        RequireTree(member.node.value<members.size(),TreeStructureError::kOwnership);
        auto& old=members[member.node.value];
        if(old && old->protocol!=region.protocol) {
          const auto* ports=retained.view.completion_ports.get();
          RequireTree(ports && CompletionPortOwns(*ports,member.node,old->protocol) &&
              CompletionPortOwns(*ports,member.node,region.protocol),TreeStructureError::kOwnership);
          const auto event=[](CloseMemberRole role){return role==CloseMemberRole::kReturnRead ||
              role==CloseMemberRole::kReturnCall || role==CloseMemberRole::kResultCheck;};
          RequireTree(!event(old->role) || !event(member.role),TreeStructureError::kOwnership);
          if(event(old->role) || (!event(member.role) && old->protocol<region.protocol))continue;
        }
        old=OriginalCloseMember{region.protocol,member.role};
      }
      for (const auto& phase : graph.phases) {
        RequireTree(phase.input.value < members.size(), TreeStructureError::kOwnership);
      }
      const auto& plan=*evaluation.for_of;
      retained.yield_returns.resize(plan.yield_returns.size());
      for (std::size_t i = 0; i < plan.yield_returns.size(); ++i) {
        const auto& route = plan.yield_returns[i];
        const auto expression = flow->expressions[route.yield.value];
        RequireTree(expression && std::holds_alternative<YieldExpr>(tree.expressions[expression->value].expression) &&
            !retained.closes[route.close.value], TreeStructureError::kOwnership);
        retained.yield_returns[i] = {*expression, route};
      }
      std::ranges::sort(retained.yield_returns, [&](auto a, auto b) { return a < b; },
          &OriginalYieldClose::expression);
      retained.delegate_returns.resize(plan.delegate_returns.size());
      for (std::size_t i = 0; i < plan.delegate_returns.size(); ++i) {

        const auto route = plan.delegate_returns[i];
        const auto expression = flow->expressions[route.yield.value];
        RequireTree(expression && std::holds_alternative<YieldExpr>(tree.expressions[expression->value].expression),
            TreeStructureError::kOwnership);
        retained.delegate_returns[i] = {*expression, route};
      }
      std::ranges::sort(retained.delegate_returns, [&](auto a, auto b) { return a < b; },
          &OriginalDelegateClose::expression);
      copy(retained.binding_values,plan.bindings);
      copy(retained.input_values,graph.input.values);copy(retained.phis,plan.iteration.phis);
      copy(retained.loops,plan.identity.loops);copy(retained.operations,plan.operations);copy(retained.values,plan.values);
      copy(retained.events.events,plan.events.events);copy(retained.events.commits,plan.events.commits);copy(retained.events.ports,plan.events.ports);
      retained.events.revision=plan.events.revision;retained.events.cfg_revision=plan.events.cfg_revision;
      retained.bindings.resize(retained.statements.size());
      for(std::uint32_t l=0;l<retained.statements.size();++l){
        const auto& node=tree.statements[retained.statements[l].value];
        const auto& loop=std::get<ForOfStmt>(node.statement);
        retained.bindings[l]={loop.target,loop.iterable,loop.body,node.origin,flow->for_of->exhaustion_scopes[l]};
      }
      auto& scratch = *std::pmr::new_delete_resource();
      std::pmr::vector<std::optional<std::uint32_t>> owners(tree.statements.size(), &scratch);
      for(std::uint32_t l=0;l<retained.statements.size();++l){
        owners[retained.statements[l].value]=l;
        if(const auto scope=retained.bindings[l].exhaustion_scope) owners[scope->value]=l;
        for (auto r = retained.view.exit_copies.First(l); r < retained.view.exit_copies.First(l + 1); ++r) {
          owners[retained.break_scopes[r].value] = l;
        }
      }
      std::pmr::vector<std::uint8_t> skips(&scratch);
      if (!flow->for_of->exit_skips.empty()) {
        skips.resize(tree.statements.size());
        for (const auto id : flow->for_of->exit_skips) {
          if (id) skips[id->value] = 1;
        }
      }
      retained.exits.resize(tree.statements.size());std::size_t exit_count=0;
      for(std::uint32_t s=0;s<tree.statements.size();++s){const auto& node=tree.statements[s];
        if (!skips.empty() && skips[s]) continue;
        if(const auto* jump=std::get_if<ContinueStmt>(&node.statement);jump&&owners[jump->target.value])retained.exits[exit_count++]={{s},*owners[jump->target.value],LoopTransferKind::kContinue,node.origin};
        if(const auto* jump=std::get_if<BreakStmt>(&node.statement);jump&&owners[jump->target.value])retained.exits[exit_count++]={{s},*owners[jump->target.value],LoopTransferKind::kBreak,node.origin};
      }
      retained.exits.resize(exit_count);
    }
    if (evaluation.for_in) {
      original->enumeration_operations.resize(evaluation.for_in->operations.size());
      std::copy(evaluation.for_in->operations.begin(), evaluation.for_in->operations.end(), original->enumeration_operations.begin());
      original->enumeration_values.resize(evaluation.for_in->values.size());
      std::copy(evaluation.for_in->values.begin(), evaluation.for_in->values.end(), original->enumeration_values.begin());
    }
    if (evaluation.for_of) {
      // Forward the iterator owner's local equations within mixed copy/phi
      // components. Recovery still verifies each save's dynamic read version.
      const auto& identity = evaluation.for_of->identity;
      RequireTree(identity.revision == graph.revision && identity.cfg_revision == graph.cfg_revision &&
          identity.canonical.size() == graph.values.size(), TreeStructureError::kOwnership);
      original->canonical_values.resize(identity.canonical.size());
      std::copy(identity.canonical.begin(), identity.canonical.end(), original->canonical_values.begin());
    } else if (evaluation.for_in) {
      auto identities = analysis::AnalyzeValueIdentities(graph);
      if (const auto* error = std::get_if<analysis::ValueSimplifyError>(&identities)) {
        switch (*error) {
          case analysis::ValueSimplifyError::kWorkLimit: return Error::kWorkLimit;
          case analysis::ValueSimplifyError::kResourceLimit: return Error::kResourceLimit;
          case analysis::ValueSimplifyError::kStaleRevision:
          case analysis::ValueSimplifyError::kRevisionLimit:
          case analysis::ValueSimplifyError::kInvalidGraph:
          case analysis::ValueSimplifyError::kCopyCycle:
          case analysis::ValueSimplifyError::kUnsupportedFlow: return Error::kOperand;
        }
      }
      auto& identity = std::get<analysis::ValueIdentities>(identities);
      original->canonical_values = std::move(identity.canonical);
    }
    if (evaluation.cells) {
      original->environments=evaluation.cells->environments;
      RequireTree(original->environments!=nullptr,TreeStructureError::kOwnership);
      // The flow borrows the existing charge while the evaluation lives.
      // Standalone callers require their result to carry the topology charge.
    }
    original->phased_defaults = tree.phased_defaults;
    if (carried || !flow->carried_declarations.empty()) {
      original->carried_accesses.resize(graph.ops.size());
      if (original->canonical_values.empty() && evaluation.cells) {
        const auto& canonical = evaluation.cells->identities.canonical;
        original->canonical_values.resize(canonical.size());
        std::copy(canonical.begin(), canonical.end(), original->canonical_values.begin());
      }
    }
    CheckTreeOperands(graph, evaluation, tree, *flow, constants, *original, exceptions && exceptions->for_of ? &*exceptions->for_of : nullptr);
    RetainCarriedBindings(evaluation, *flow, *original);
    if (!original->carried_slots.empty()) VerifyRenewalBindings(tree, *original);
    CheckTreeCorrespondenceOrigins(graph, evaluation, tree, *flow, *original);
    RetainClassInitializationPorts(graph, tree, *original);
    if(evaluation.object_rest)RetainObjectRests(graph,evaluation,tree,*original);
    flow->original=std::move(original);
    return TreeSemantics{graph.revision, graph.cfg_revision, std::size_t{}, std::uint64_t{}, std::move(*flow)};
  } catch (const TreeSemanticFailure& detail) {
    if (failure) *failure = detail;
    return detail.kind;
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit       ? Error::kWorkLimit
           : error == TreeStructureError::kResourceLimit ? Error::kResourceLimit
                                                         : Error::kOperand;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<TreeSemantics, TreeSemanticError> VerifyTreeSemantics(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    ExpressionConstants constants, TreeSemanticFailure* failure,
    TreeControlCheck control_check, TreeAssemblyFacts* assembly) {
  return VerifyTreeSemantics(graph, control, evaluation, tree, constants,
      failure, control_check, assembly, nullptr);
}
std::variant<TreeSemantics, TreeSemanticError> VerifyTreeSemantics(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    ExpressionConstants constants, TreeSemanticFailure* failure,
    TreeControlCheck control_check, TreeAssemblyFacts* assembly,
    const analysis::ValueEnvironments* admitted_environments) {
  const MethodPerformanceScope performance(MethodPhase::kTreeValidation);
  auto result = VerifySemantics(graph, control, evaluation, tree, constants, nullptr,
      control_check, failure, assembly, admitted_environments);
  if (failure) if (const auto* error = std::get_if<TreeSemanticError>(&result)) failure->kind = *error;
  return result;
}
std::variant<TreeSemantics, TreeSemanticError> VerifyExceptionTreeSemantics(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    ExpressionConstants constants, TreeControlCheck control_check,
    TreeSemanticFailure* failure, TreeAssemblyFacts* assembly) {
  return VerifyExceptionTreeSemantics(graph, exceptions, evaluation, tree, constants,
      control_check, failure, assembly, nullptr);
}
std::variant<TreeSemantics, TreeSemanticError> VerifyExceptionTreeSemantics(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    ExpressionConstants constants, TreeControlCheck control_check,
    TreeSemanticFailure* failure, TreeAssemblyFacts* assembly,
    const analysis::ValueEnvironments* admitted_environments) {
  const MethodPerformanceScope performance(MethodPhase::kTreeValidation);
  const auto staged = WithResultStages(exceptions, evaluation);
  auto result = VerifySemantics(graph, staged.control.skeleton, evaluation, tree, constants, &staged,
      control_check, failure, assembly, admitted_environments);
  if (failure) if (const auto* error = std::get_if<TreeSemanticError>(&result)) failure->kind = *error;
  return result;
}
}  // namespace abcd::source
