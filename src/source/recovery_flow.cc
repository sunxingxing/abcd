// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "object_installation_flow.h"
#include "recovery_flow.h"
#include "method_performance.h"
#include "method_recovery.h"

#include <algorithm>
#include <bit>
#include <forward_list>
#include <limits>
#include <map>
#include <stdexcept>

#include "binding_initializer.h"
#include "binding_normalization.h"
#include "class_initialization_ports.h"
#include "carried_recovery.h"
#include "class_inner_scope.h"
#include "class_tree.h"
#include "close_frame_selection.h"
#include "completion_ports.h"
#include "concurrent_tree.h"
#include "environment_renewal_binding.h"
#include "exception_stage_recovery.h"
#include "expression_children.h"
#include "expression_observation.h"
#include "flow_dominance.h"
#include "flow_kind_scratch.h"
#include "flow_units.h"
#include "guarded_catch_verification.h"
#include "loop_syntax.h"
#include "parameter_expression_tree.h"
#include "parameter_recovery.h"
#include "phased_parameter_defaults.h"
#include "recovery_projection.h"
#include "recovery_scratch.h"
#include "switch_syntax.h"
#include "template_tree.h"
namespace abcd::source {
namespace {
RecoveryFlowInputs::GuardIndex IndexParameterGuards(const FunctionTree& tree) {
  RecoveryFlowInputs::GuardIndex guards;
  if (!tree.parameter_expressions) return guards;
  const auto& parameters = *tree.parameter_expressions;
  for (const auto& event : parameters.Certificate().events) {
    const auto& op = parameters.Input().ops[event.operation.value];
    if (!std::holds_alternative<analysis::ValueGuard>(op.operation)) continue;
    const auto id = parameters.Operations()[event.operation.value];
    if (guards.empty()) guards.resize(tree.expressions.size());
    RequireTree(id && id->value < guards.size() && !guards[id->value], TreeStructureError::kOwnership);
    guards[id->value] = event.operation;
  }
  return guards;
}
void VerifyRecoveryFlowInputs(const FunctionTree& tree,
    const OriginalFlow* original) {
  if (tree.class_inner) VerifyClassInnerScope(tree);
  VerifyAllSwitchSyntax(tree);
  if (original) {
    CheckOriginalFlow(tree, *original);
    VerifyRenewalBindings(tree, *original);
    VerifyGuardedCatchInput(original->guarded_catches);
    VerifyInactiveOriginalRegions(*original);
    VerifyOriginalConcurrent(tree, *original);
    VerifyOriginalTemplates(tree, *original);
    if (original->parameter_defaults)
      VerifyParameterDefaultInput(tree, *original->parameter_defaults);
  }
  if (tree.parameter_expressions) VerifyParameterExpressionTree(tree);
}
}
RecoveryFlowInputs RecoveryFlowInputs::Verify(const FunctionTree& tree,
    const OriginalFlow* original) {
  VerifyRecoveryFlowInputs(tree, original);
  auto lexical=BuildLexicalFlowIndex(tree);
  RecoveryFlowInputs inputs(tree,original,std::move(lexical));
  inputs.parameter_guards_ = IndexParameterGuards(tree);
  if (original && original->cells)
    inputs.cells_ = std::make_shared<const OriginalCellIndex>(tree, *original);
  return inputs;
}
bool RecoveryFlowInputs::Matches(const FunctionTree& tree, const OriginalFlow* original) const {
  return tree_ == &tree && original_ == original &&
      value_ == tree.value_revision && cfg_ == tree.cfg_revision &&
      (!original || (original->value_revision == value_ && original->cfg_revision == cfg_));
}
namespace {
using Error=TreeStructureError;
using Point=FlowPoint;
const OriginalCarriedAccess* PendingOriginalCellAccess(const OriginalFlow& original,
                                                       analysis::OpId operation) {
  if (operation.value >= original.carried_accesses.size()) return nullptr;
  const auto& access = original.carried_accesses[operation.value];
  return access && access->pending ? &*access : nullptr;
}
}  // namespace
OriginalCellIndex::OriginalCellIndex(const FunctionTree& tree, const OriginalFlow& original) {
  RequireTree(static_cast<bool>(original.cells), Error::kOwnership);
  const auto& cells = *original.cells;
  if (original.environments && !original.environments->flow.allocations.empty()) {
    allocations.resize(original.operations.size());
    for (const auto& item : original.environments->flow.allocations) {
      RequireTree(item.instruction < allocations.size(), Error::kOwnership);
      allocations[item.instruction] = item.environment;
    }
  }
  for (std::size_t i = 0; i < cells.references.size(); ++i) {
    const auto& ref = cells.references[i];
    if (!ref) continue;
    RequireTree(i < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    RequireTree(ref->cell.value < cells.bindings.size() && ref->expression.value < tree.expressions.size(),
                Error::kOwnership);
    if (sites.empty()) sites.resize(tree.expressions.size());
    const analysis::OpId op{static_cast<std::uint32_t>(i)};
    const auto* pending = PendingOriginalCellAccess(original, op);
    RequireTree(!pending || pending->cell == ref->cell, Error::kOwnership);
    const auto binding = pending ? pending->binding : cells.bindings[ref->cell.value].binding;
    const bool load = ref->kind == CellAccessKind::kLoad;
    auto& site = sites[ref->expression.value];
    auto& slot = load ? site.read : site.write;
    RequireTree(!slot || slot == binding, Error::kOwnership);
    slot = binding;
    accesses.push_back({op, ref->expression, load});
  }
}
namespace {
struct HeaderProgram {
  StmtId loop;
  LoopCompletionTransfer transfer;
  std::optional<StmtId> retained;
  Point exit;
  FlowScopeContext scope;
};
struct LoopBodyProgram {std::uint32_t first;std::optional<StmtId> retained;};
enum class ExpressionRole : std::uint8_t {kValue,kArgumentCarrier};
struct Context {
  Point next,thrown;
  std::optional<Point> finalizer;
  std::optional<DiscardedId> discarded;
  std::optional<StmtId> owner;
  std::optional<SymbolId> transport;
  const HeaderProgram* header = nullptr;
  FlowLoopContext loop_scope=UnmodeledScope{};
  std::optional<StmtId> iteration;
  std::uint32_t body_position = 0;
  FlowValueUse value_use=FlowValueUse::kObserved;
  FlowStatementRetention retention=FlowStatementRetention::kOptional;
  ExpressionRole expression_role=ExpressionRole::kValue;
  bool entry_evaluation=false;
  bool parameter_initializer=false;
  // Return/jump cleanup and the route to the nearest catch are distinct.
  // A protected body reaches its own catch before any enclosing finally.
  std::optional<Point> throw_cleanup;
  FlowExceptionContext Exceptions() const { return {thrown,throw_cleanup}; }
  Context Operand(Point continuation,FlowValueUse use=FlowValueUse::kObserved) const {
    auto result=*this;result.next=continuation;result.value_use=use;result.expression_role=ExpressionRole::kValue;return result;
  }
  Context Child(Point continuation,StmtId parent,FlowStatementRetention retained=FlowStatementRetention::kOptional) const {
    auto result=Operand(continuation);result.owner=parent;result.discarded.reset();result.entry_evaluation=false;result.parameter_initializer=false;result.retention=retained;return result;
  }
};
struct Statement {StmtId id;Context context;};
struct Expression {ExprId id;Context context;};
struct IterationEnclosure { std::optional<StmtId> loop; };
struct NativeCloseRouteKey {
  StmtId loop;
  std::optional<StmtId> stop;
  analysis::PendingCompletionKind pending;
  Point target;
  FlowCompletion completion;
  Point thrown;
  auto operator<=>(const NativeCloseRouteKey&) const = default;
};
struct NativeCloseRouteLess {
  bool operator()(const NativeCloseRouteKey& a,const NativeCloseRouteKey& b)const {
    return a<b;
  }
};
using Task=std::variant<Statement,Expression>;
enum class ReadState : std::uint8_t {kUnseen,kPending,kDone};
using MethodRecovery = analysis::MethodAnalysisContext::Recovery;
class FlowBuilder {
 public:
  FlowBuilder(const FunctionTree& tree,LegacyFlowProjection projection,RecoveryFlow& storage,
              MethodRecovery* method = nullptr, FlowTraversal::Replay* replay = nullptr)
      : activation_(storage.scopes ? *storage.scopes : storage.scopes.emplace()),
        base_(method ? &method->original_graph : nullptr),
        intrinsics_(method ? &method->intrinsics : nullptr), method_(method),
        replay_(replay), tree_(tree), projection_(projection), close_routes_(NativeCloseRouteLess{}, &rows_), result_(storage) {
    events_=std::move(result_.events);edges_=std::move(result_.edges);
    definitions_=std::move(result_.definitions);definitions_.clear();references_=std::move(result_.references);references_.clear();
    names_=std::move(result_.names);names_.clear();
    discarded_=std::move(result_.discarded);discarded_.clear();
    decltype(result_.stage_boundaries){}.swap(result_.stage_boundaries);
    decltype(result_.result_stage_boundaries){}.swap(result_.result_stage_boundaries);
    decltype(result_.repeated_pattern_saves){}.swap(result_.repeated_pattern_saves);
    result_.properties.clear();
    result_.class_initializations.clear();
    result_.derived_constructions.clear();
    result_.derived_bindings.clear();
    result_.aggregates.clear();
    result_.argument_carriers.clear();
    result_.snapshot_slots.clear();
    result_.invocation_values.clear();
    result_.parameter_defaults.clear();
    result_.parameter_expression_events.clear();
    result_.parameter_guards.clear();
    result_.captured_inputs.clear();
    result_.unit_captures.clear();
    decltype(result_.carried_opaque_values){}.swap(result_.carried_opaque_values);
  }
  void Run(FlowDominanceCache& topology, FlowKindStorage::GraphStorage* graph_buffers) {
    RequireTree(!projection_.canonical_order || projection_.canonical_order->MatchesTree(tree_), Error::kOwnership);
    if (projection_.checked_inputs)
      RequireTree(projection_.checked_inputs->Matches(tree_, projection_.original), Error::kOwnership);
    else
      VerifyRecoveryFlowInputs(tree_, projection_.original);
    std::optional<CanonicalBindingProjection> owned_bindings;
    if (projection_.canonical_bindings) {
      RequireTree(projection_.canonical_bindings->Matches(
          tree_.symbols.size(), projection_.aliases, projection_.storage), Error::kOwnership);
    } else {
      owned_bindings.emplace(tree_.symbols.size(), projection_.aliases, projection_.storage);
      projection_.aliases = owned_bindings->Aliases();
      projection_.storage = owned_bindings->Storage();
    }
    // A prior physical layout may supply capacity, never scope evidence.
    activation_.lexical.reset();
    activation_.loops.reset();
    activation_.events.clear();
    activation_.loop_events.clear();
    result_.original=projection_.original;
    // Final truth facts belong to the old proposal. Only the common joint
    // solve may populate them; capacity reuse is not fact reuse.
    decltype(result_.normal_truths){}.swap(result_.normal_truths);
    std::optional<SourceCells> owned_cells;
    if(!projection_.cells){owned_cells=AnalyzeSourceCells(tree_);projection_.cells=&*owned_cells;}
    RequireTree(projection_.cells->owner==&tree_&&projection_.cells->access.size()==tree_.symbols.size(),Error::kOwnership);
    result_.unit_captures_complete=projection_.cells->captures_complete;
    if (result_.original) {
      carried_ = IndexCarriedRecovery(tree_, *result_.original);
      CheckCarriedProjection();
    }
    RequireTree(projection_.normal_kinds.empty()||projection_.normal_kinds.size()==tree_.expressions.size(),Error::kOwnership);
    // The projection bootstrap fills the graph column directly. Standalone
    // callers can either reuse that same storage or supply an external span.
    const auto domains = projection_.normal_kinds;
    if (domains.size() > result_.normal_kinds.size()) {
      result_.normal_kinds.assign(domains.begin(), domains.end());
    } else {
      // A caller reusing a subrange must copy before shrinking the owner.
      if (!domains.empty() && domains.data() != result_.normal_kinds.data())
        std::copy(domains.begin(), domains.end(), result_.normal_kinds.begin());
      result_.normal_kinds.resize(domains.size());
    }
    ClearAndResize(result_.normal_exits,projection_.original?tree_.expressions.size():0);
    // Native events/properties already own source-only completion semantics.
    // Normal SSA and phased SSA share action/result withdrawal. Source-only
    // trees need no extra raw correspondence index.
    const bool has_enumerations = projection_.original ? !projection_.original->enumerations.empty() :
        std::any_of(tree_.statements.begin(),tree_.statements.end(),[](const auto& s){return std::holds_alternative<ForInStmt>(s.statement);});
    ClearAndResize(result_.enumerations,has_enumerations?tree_.statements.size():0);
    ClearAndResize(result_.iterations,projection_.original&&projection_.original->iterations?tree_.statements.size():0);
    iteration_scopes_.resize(result_.iterations.size());
    if (result_.original && result_.original->iterations && !result_.original->iterations->retained_returns.empty()) {
      const auto& native = *result_.original->iterations;
      retained_syntax_.resize(tree_.statements.size());
      retained_handlers_.resize(native.retained_returns.size());
      for (std::size_t i = 0; i < native.retained_returns.size(); ++i) {
        const auto& route = native.retained_returns[i];
        RequireTree(route.wrapper.value < retained_syntax_.size() && route.statement.value < retained_syntax_.size() &&
            route.guard.value < retained_syntax_.size() && route.cleanup.value < retained_syntax_.size() &&
            !retained_syntax_[route.statement.value].returns && !retained_syntax_[route.guard.value].guard,
            Error::kOwnership);
        const auto* wrapper = std::get_if<TryStmt>(&tree_.statements[route.wrapper.value].statement);
        RequireTree(wrapper && wrapper->finalizer && !wrapper->handler, Error::kOwnership);
        retained_syntax_[route.wrapper.value].wrapper = true;
        retained_syntax_[wrapper->finalizer->value].finalizer = true;
        retained_syntax_[route.statement.value].returns = i;
        retained_syntax_[route.guard.value].guard = i;
      }
    }

    if (result_.original && result_.original->iterations && !result_.original->notifications.empty()) {
      const auto& native = *result_.original->iterations;
      if (native.view.retained_close_count && native.retained_returns.empty()) {
        notified_closes_.resize(tree_.statements.size());
        for (std::size_t i = 0; i < native.view.closes.size(); ++i) {
          const auto* close = native.view.closes[i];
          if (!close || !close->requires_finalizer) continue;
          RequireTree(i < native.closes.size() && native.closes[i] &&
              native.closes[i]->value < notified_closes_.size(), Error::kOwnership);
          auto& owner = notified_closes_[native.closes[i]->value];
          RequireTree(!owner && close->protocol.value < native.statements.size(), Error::kOwnership);
          owner = native.statements[close->protocol.value];
        }
      }
    }
    result_.iteration_closes.clear();
    const bool phased=projection_.original&&!projection_.original->phases.empty();
    if(!projection_.original) {
      decltype(result_.actions){}.swap(result_.actions);
      decltype(result_.original_actions){}.swap(result_.original_actions);
    }
    if(!phased) {
      decltype(result_.original_phases){}.swap(result_.original_phases);
      decltype(result_.original_exceptions){}.swap(result_.original_exceptions);
      decltype(result_.original_handlers){}.swap(result_.original_handlers);
    }
    result_.member_updates.clear();
    result_.numeric_updates.clear();
    ClearAndResize(result_.actions,projection_.original?tree_.expressions.size():0);
    ClearAndResize(result_.original_actions,projection_.original?projection_.original->operations.size():0);
    if(projection_.original)statement_actions_.resize(tree_.statements.size());
    if(tree_.concurrent)statement_notifications_.resize(tree_.statements.size());
    ClearAndResize(result_.property_initializers,tree_.properties.size());
    RequireTree(projection_.statement_values.empty()||projection_.statement_values.size()==tree_.statements.size(),Error::kOwnership);
    RequireTree(projection_.forwarded_values.empty()||projection_.forwarded_values.size()==tree_.statements.size(),Error::kOwnership);
    RequireTree(projection_.loop_declarations.empty()||projection_.loop_declarations.size()==tree_.statements.size(),Error::kOwnership);
    RequireTree(projection_.stable_entries.empty()||projection_.stable_entries.size()==tree_.symbols.size(),Error::kOwnership);
    RequireTree(projection_.read_bindings.empty()||projection_.read_bindings.size()==tree_.symbols.size(),Error::kOwnership);
    RequireTree(projection_.read_sources.empty()||projection_.read_sources.size()==tree_.expressions.size(),Error::kOwnership);
    RequireTree(projection_.normal_bindings.empty()||projection_.normal_bindings.size()==tree_.expressions.size(),Error::kOwnership);
    RequireTree(projection_.source_scopes.loop_owners.empty()||projection_.source_scopes.loop_owners.size()==tree_.statements.size(),Error::kOwnership);
    // Most functions have neither a projected initializer nor a catch parameter.
    scope_lifetimes_.resize(tree_.scopes.size());
    statement_scopes_.resize(tree_.statements.size(),UnmodeledScope{});
    for (std::size_t i=0;i<projection_.initializers.size();++i) {
      if (const auto& initializer=projection_.initializers[i]) {
        if (initializers_.empty()) initializers_.resize(tree_.expressions.size());
        initializers_[initializer->assignment.value]=StmtId{static_cast<std::uint32_t>(i)};
      }
    }
    ClearAndResize(result_.statement_semantics,tree_.statements.size());
    result_.statement_order.clear();
    ClearAndResize(result_.loops,0);
    if(projection_.loops) {
      RequireTree(projection_.loops->conditions.size()==tree_.statements.size() &&
          projection_.loops->transitions.size()==tree_.statements.size() &&
          projection_.loops->tail_starts.size()==tree_.statements.size(),Error::kOwnership);
    }
    repeats_.resize(tree_.statements.size());
    // Grammar owns the retained entry of each native environment. Index once;
    // no optimizer infers first allocation from AST/CFG adjacency or ScopeId.
    RequireTree(projection_.source_scopes.loop_allocations.empty() || projection_.source_scopes.loop_allocations.size()==tree_.symbols.size(),Error::kOwnership);
    if (!projection_.source_scopes.loop_allocations.empty()) {
      const auto* cached = method_ && method_->native_plan ? &*method_->native_plan : nullptr;
      std::pmr::vector<NativeLoopPlan::Input> rows(&rows_);
      std::size_t matched = 0;
      for (std::size_t i = 0; i < projection_.source_scopes.loop_allocations.size(); ++i) {
        const auto& native = projection_.source_scopes.loop_allocations[i];
        if (!native) continue;
        RequireTree(native->entry.value < tree_.statements.size() && native->loop.value < tree_.statements.size(),
                    Error::kOwnership);
        RequireTree(!projection_.omitted[native->entry.value] &&
                    std::holds_alternative<LoopStmt>(tree_.statements[native->loop.value].statement), Error::kOwnership);
        const auto binding = Resolve(SymbolId{static_cast<std::uint32_t>(i)});
        RequireTree(binding.value < tree_.symbols.size(), Error::kOwnership);
        const NativeLoopPlan::Input input{binding, native->loop, native->entry};
        if (cached && rows.empty()) {
          if (matched < cached->inputs.size() && cached->inputs[matched] == input) {
            ++matched;
            continue;
          }
          rows.assign(cached->inputs.begin(), cached->inputs.begin() + matched);
        }
        rows.push_back(input);
      }
      if (!rows.empty()) {
        if (method_ && !cached) native_ = &method_->native_plan.emplace(rows, method_->Resource());
        else native_ = &local_plan_.emplace(rows, &rows_);
      } else if (matched) {
        // A shorter occurrence stream can drop the last member of a loop.
        native_ = matched == cached->inputs.size() ? cached :
            &local_plan_.emplace(std::span<const NativeLoopPlan::Input>(cached->inputs).first(matched), &rows_);
      }
    }
    native_scopes_ = projection_.loops && native_;
    if (projection_.checked_inputs) {
      parameter_guards_ = projection_.checked_inputs->ParameterGuards();
    } else {
      local_guards_ = IndexParameterGuards(tree_);
      parameter_guards_ = local_guards_;
    }
    current_loop_=IncomingScope{};
    exits_.resize(tree_.statements.size());seen_.resize(tree_.expressions.size());
    static_assert(FlowValueUse{} == FlowValueUse::kUnmodeled);
    ClearAndResize(result_.value_uses,tree_.expressions.size());
    ClearAndResize(result_.expression_transports,projection_.transported_reads.empty()?0:tree_.expressions.size());
    if (graph_buffers) graph_buffers->SupplyScopes(activation_, native_scopes_);
    InitializeSourceEntries();
    Link(dispatch_,terminal_,FlowCompletion::kConservativeCleanup);
    entry_=New();auto previous=entry_;
    for(std::size_t i=0;i<tree_.symbols.size();++i) {
      const auto kind = tree_.symbols[i].kind;
      if (kind != BindingKind::kFunctionSelf &&
          kind != BindingKind::kClassInner)
        continue;
      const auto initialized = Define(SymbolId{static_cast<std::uint32_t>(i)},
                                      kind == BindingKind::kClassInner
                                          ? FlowDefinitionKind::kClassInner
                                          : FlowDefinitionKind::kFunctionSelf);
      Link(previous,initialized);previous=initialized;
    }
    std::size_t default_index=0;
    for(std::size_t i=0;i<tree_.parameters.size();++i) {
      const auto& parameter=tree_.parameters[i];
      const auto initialized=Define(parameter.symbol,parameter.rest?FlowDefinitionKind::kRestParameter:FlowDefinitionKind::kParameter);
      const OriginalParameterDefault* joint=nullptr;
      if(result_.original&&result_.original->parameter_defaults) {
        const auto& entries=result_.original->parameter_defaults->entries;
        if(default_index<entries.size()&&entries[default_index].proof.parameter==i)joint=&entries[default_index++];
      }
      const auto expression_default =
          tree_.parameter_expressions ? tree_.parameter_expressions->Roots()[i]
              : tree_.phased_defaults ? parameter.initializer : std::optional<ExprId>{};
      if (expression_default) {
        RequireTree(
            !parameter.rest && parameter.initializer == expression_default,
            Error::kOwnership);
        const auto argument = New(), decision = New(), provided = New(),
                   missing = New();
        Context invocation{missing, terminal_, {}};
        invocation.entry_evaluation = true;
        invocation.parameter_initializer = bool(tree_.parameter_expressions);
        Link(previous, argument);
        Link(argument, decision);
        Link(decision, provided, FlowCompletion::kNotTaken);
        Link(decision, Expr(*expression_default, invocation),
             FlowCompletion::kTaken);
        Link(provided, initialized);
        Link(missing, initialized);
        Append(
            result_.parameter_defaults,
            {ParameterId{static_cast<std::uint32_t>(i)}, argument, decision,
             provided, missing, initialized, *expression_default, terminal_});
      } else if (joint) {
        RequireTree(!parameter.rest&&parameter.initializer==joint->initializer,Error::kOwnership);
        const auto argument=New(),decision=New(),provided=New(),missing=New();
        Context invocation{missing,terminal_,{}};invocation.entry_evaluation=true;
        Link(previous,argument);Link(argument,decision);
        Link(decision,provided,FlowCompletion::kNotTaken);
        Link(decision,Expr(joint->initializer,invocation),FlowCompletion::kTaken);
        Link(provided,initialized);Link(missing,initialized);
        Append(result_.parameter_defaults,{ParameterId{static_cast<std::uint32_t>(i)},argument,decision,provided,missing,initialized,joint->initializer,terminal_});
      } else if (parameter.rest) {
        const auto creation=New({FlowEventKind::kEvaluation});
        const auto effects=NormalValueEffects(EmptyArrayExpr{},{},kSourceResourceFailures);
        events_[creation.value].effects=effects;events_[creation.value].effect=effects.Evaluation();
        events_[creation.value].entry_evaluation=true;
        Link(previous,creation);Link(creation,initialized);
        if(effects.exceptional==analysis::ExceptionalCompletion::kMayThrow)Link(creation,terminal_,FlowCompletion::kThrow);
        Append(result_.invocation_values,{ParameterId{static_cast<unsigned>(i)},creation,*events_[initialized.value].definition});
      } else
        Link(previous, initialized);
      previous=initialized;
    }
    Link(previous,result_.statements[tree_.body.value]);
    Context body{terminal_,terminal_,{}};body.retention=FlowStatementRetention::kRequired;
    tasks_.emplace_back(std::in_place_type<Statement>, tree_.body, body);
    while (!tasks_.empty()) {
      // Child emission can reallocate the stack. Detach exactly one task
      // and borrow it throughout dispatch.
      const auto task = tasks_.back();
      tasks_.pop_back();
      std::visit([&](const auto& at) { Build(at); }, task);
    }
    auto& result=result_;
    result.identity=tree_.identity;result.value_revision=tree_.value_revision;result.cfg_revision=tree_.cfg_revision;
    result.entry=entry_;result.terminal=terminal_;
    // The original scope parent forest is unchanged by a source proposal.
    // Each graph still owns its activation points and native loop scopes.
    activation_.lexical = projection_.checked_inputs ?
        projection_.checked_inputs->LexicalIndex() : BuildLexicalFlowIndex(tree_);
    if (native_scopes_)
      activation_.loops = BuildLoopFlowIndex(loop_scopes_, method_ ? &method_->loop_index : nullptr);
    // An omitted subtree can shorten the physical edge stream.
    events_.resize(event_cursor_);
    edges_.resize(edge_cursor_);
    result.events=std::move(events_);result.edges=std::move(edges_);
    result.retired_edges=0;result.edge_activity_revision=0;result.linked_edges=true;
    result.definitions=std::move(definitions_);result.references=std::move(references_);result.names=std::move(names_);
    result.discarded=std::move(discarded_);
    if(result.original)for(auto& reference:result.references) {
      if(const auto* expression=std::get_if<ExprId>(&reference.site)) {
        const auto range=result.original->input_ranges[expression->value];
        if(range.count)reference.original=range;
      }
    }
    const auto& scopes=projection_.source_scopes;
    RequireTree(scopes.occurrences.empty() || scopes.occurrences.size()==tree_.statements.size(),Error::kOwnership);
    RequireTree(scopes.bindings.empty() || scopes.bindings.size()==tree_.symbols.size(),Error::kOwnership);
    RequireTree(scopes.allocations.empty() || scopes.allocations.size()==scopes.regions.size(),Error::kOwnership);
    RequireTree(scopes.unique_spellings.empty() || scopes.unique_spellings.size()==tree_.symbols.size(),Error::kOwnership);
    RequireTree(scopes.spellings.empty()||scopes.spellings.size()==tree_.symbols.size(),Error::kOwnership);
    RequireTree(scopes.names.empty()||scopes.names.size()==tree_.names.size(),Error::kOwnership);
    BindSourceScopeLayout(scopes);
    const auto regions = result.SourceRegions();
    Resize(result.bindings,tree_.symbols.size());
    for(std::size_t i=0;i<tree_.symbols.size();++i) {
      result.bindings[i]={tree_.symbols[i].kind,
          !projection_.private_bindings.empty() && projection_.private_bindings[i]
              ? FlowBindingExposure::kPrivate : FlowBindingExposure::kObservable};
      const auto scope=tree_.symbols[i].scope;
      if(scope_lifetimes_[scope.value]) {
        result.bindings[i].lifetime=*scope_lifetimes_[scope.value];
        result.bindings[i].allocation=scope_lifetimes_[scope.value]->enter;
      }
      else switch(tree_.symbols[i].kind) {
          case BindingKind::kCaptureRequirement:
            throw Error::kBinding;
          case BindingKind::kClassInner:
            RequireTree(bool(tree_.class_scope), Error::kBinding);
            result.bindings[i].lifetime = EnclosingBindingLifetime{};
            break;
          case BindingKind::kParameter:
          case BindingKind::kFunctionSelf:
          case BindingKind::kCapture:
          case BindingKind::kModule:
            result.bindings[i].lifetime = EnclosingBindingLifetime{};
            break;
          case BindingKind::kLocal:
          case BindingKind::kCompilerTemporary:
          case BindingKind::kCatchParameter:
            result.bindings[i].lifetime = UnmodeledBindingLifetime{};
            break;
      }
      if(!projection_.stable_entries.empty())result.bindings[i].stable_entry=projection_.stable_entries[i]!=0;
      if(!scopes.unique_spellings.empty())result.bindings[i].unique_spelling=scopes.unique_spellings[i]!=0;
      if(!scopes.bindings.empty()) {
        result.bindings[i].scope=scopes.bindings[i];
        if(const auto region_id=result.BindingRegion(SymbolId{static_cast<std::uint32_t>(i)})) {
          RequireTree(region_id->value<regions.size(),Error::kOwnership);
          const auto& region=regions[region_id->value];
          RequireTree(!scopes.occurrences.empty()&&region.first<region.last,Error::kOwnership);
          if(std::holds_alternative<ProjectedBindingScope>(result.bindings[i].scope)) {
            // Current source ownership replaces the original allocation site.
            // Lexical containment alone cannot certify a projected unit.
            result.bindings[i].lifetime=UnmodeledBindingLifetime{};result.bindings[i].allocation.reset();
            if(!scopes.allocations.empty())std::visit([&](const auto& allocation) {
              using T=std::decay_t<decltype(allocation)>;
              if constexpr(std::is_same_v<T,ScopeId>) {
                RequireTree(allocation.value<scope_lifetimes_.size(),Error::kOwnership);
                if(scope_lifetimes_[allocation.value]) {
                  result.bindings[i].lifetime=*scope_lifetimes_[allocation.value];
                  result.bindings[i].allocation=scope_lifetimes_[allocation.value]->enter;
                }
              } else if constexpr(std::is_same_v<T,LegacyLoopAllocation>)
                result.bindings[i].lifetime=CompletionOnlyLifetime{};
              else {static_assert(std::is_same_v<T,UnmodeledSourceAllocation>);}
            },scopes.allocations[region_id->value]);
          }
        }
      }
    }
    if (native_) {
      for (const auto row : native_->members) {
        const auto& member = native_->inputs[row];
        const auto point = result.statements[member.entry.value];
        RequireTree(result.events[point.value].kind == FlowEventKind::kEnterLoopEnvironment &&
                    result.events[point.value].loop_environment == member.loop, Error::kOwnership);
        auto& binding = result.bindings[member.binding.value];
        binding.allocation = point;
        if (native_scopes_ && !result.loops.empty() && result.loops[member.loop.value] &&
            result.loops[member.loop.value]->entry_allocation)
          binding.lifetime = LoopBindingLifetime{member.loop};
        else binding.lifetime = CompletionOnlyLifetime{};
      }
    }
    // Storage composes identities; immutable read aliases do not manufacture
    // closed-cell proofs. Any externally reachable canonical member taints its
    // resolved slot. The canonical producer is shared by current/trial owners.
    for(std::size_t i=0;i<result.bindings.size();++i){result.bindings[i].cell_access=projection_.cells->access[i];}
    for(std::size_t i=0;i<result.bindings.size();++i){
      const auto root=Resolve(SymbolId{static_cast<std::uint32_t>(i)});
      RequireTree(root.value<result.bindings.size(),Error::kBinding);
      auto& access=result.bindings[root.value].cell_access;
      access=JoinCellVisibility(*access,projection_.cells->access[i]);
    }
    for(auto& binding:result.bindings){if(binding.MayBeChangedByUserCode())binding.stable_entry=false;}
    for(const auto& definition:result.definitions) {
      auto& binding=result.bindings[definition.binding.value];
      if(definition.kind==FlowDefinitionKind::kInitializer ||
          (definition.kind==FlowDefinitionKind::kUndefined && !binding.declaration))
        {binding.declaration=definition.declaration;binding.initialization=definition.kind;}
    }
    // Supplied native declarations supersede original empty placeholders even
    // after dead-value removal changes Initialize(value) to Initialize(undefined).
    // Declaration ownership comes from the plan, never definition arena order.
    for(const auto& definition:result.definitions) {
      if(!definition.declaration)continue;
      const auto statement=definition.declaration->value;
      const bool native=!projection_.initializers.empty() && projection_.initializers[statement].has_value();
      const bool outlined=!projection_.declaration_completions.empty() &&
          projection_.declaration_completions[statement] &&
          projection_.declaration_completions[statement]->kind==DeclarationCompletionKind::kInitialize;
      if((native||outlined) && (definition.kind==FlowDefinitionKind::kInitializer || definition.kind==FlowDefinitionKind::kUndefined)) {
        auto& binding=result.bindings[definition.binding.value];
        binding.declaration=definition.declaration;binding.initialization=definition.kind;
        if(native&&scopes.bindings.empty())binding.scope=UnmodeledBindingScope{};
      }
    }
    FlowBindingNames storage;
    storage.presence = std::move(result.binding_presence);
    storage.shadows = std::move(result.source_shadows);
    storage.index = std::move(result.source_names);
    auto analyzed_names = AnalyzeFlowBindingNames(result, scopes.shadows, std::move(storage));
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed_names))throw *error;
    auto names=std::get<FlowBindingNames>(std::move(analyzed_names));
    result.source_shadows=std::move(names.shadows);result.binding_presence=std::move(names.presence);
    result.source_names=std::move(names.index);
    ResolveObjectInstallationActions(tree_, result);
    ProjectOriginal(topology);
    yield_throw_entries_.clear();

    // An enumeration can enter a surrounding iterator's close directly or
    // through a transparent handler. Verify those destinations before their
    // enumeration consumer. The original actions already include its ports.
    std::vector<FlowCloseFailureArrival> close_arrivals;
    {
      PhaseArena routing;
      std::pmr::vector<std::optional<FlowPoint>> relay_targets{&routing},
          enumeration_continuations{&routing}, forwarding_targets{&routing};
      if (result.original && result.original->iterations) {
        if (const auto& ports = result.original->iterations->view.completion_ports) {
          relay_targets.resize(ports->relay_gates.size());
          if (!ports->forward_entries.empty() ||
              (!result.original->iterations->view.forwarding.regions.empty() &&
               std::ranges::any_of(ports->entries, [](const auto& entry) {
                 return entry.disposition == CompletionPortDisposition::kClosedThrow;
               })))
            forwarding_targets.resize(result.original->exceptional_exits.size());
        }
        if (!result.original->enumeration_exits.empty() && !result.original->iterations->enclosing_transfers.empty())
          enumeration_continuations.resize(tree_.statements.size());
      }
      auto* snapshots = result.original && !result.original->exception_stages.empty() ? &close_arrivals : nullptr;
      VerifyForOfRecovery(tree_,result,topology,statement_actions_,relay_targets,snapshots,repeats_,
          enumeration_continuations,forwarding_targets);
      VerifyProtocolForwardingRecovery(tree_,result,relay_targets,forwarding_targets);
      VerifyForInRecovery(tree_, result, enumeration_continuations);
    }
    IndexOriginalEvaluationDemand(result);
    result.stage_boundaries = VerifyExceptionStageRecovery(result, &tree_, &projection_, &topology,
        close_arrivals, projected_reads_);
    decltype(close_arrivals){}.swap(close_arrivals);
    // The expression port builder already runs the same check and publishes
    // its result for this flow. The verifier remains available for edits.
    RequireTree(!tree_.parameter_expressions || !tree_.phased_defaults,
                Error::kOwnership);
    if (tree_.parameter_expressions)
      BuildParameterExpressionPorts(tree_, result);
    else
      VerifyParameterDefaultFlow(tree_, result);
    VerifyClassInitializationRecovery(tree_, result, &topology);
  }
 private:
  void BindSourceScopeLayout(const SourceScopeProjection& scopes) {
    const auto copy = [&](auto& destination, auto source) {
      Resize(destination, source.size());
      std::ranges::copy(source, destination.begin());
    };
    result_.source_scope_layout.reset();
    if (!scopes.fixed_layout) {
      copy(result_.source_regions, scopes.regions);
      copy(result_.source_occurrences, scopes.occurrences);
      copy(result_.source_spellings, scopes.spellings);
      copy(result_.source_name_spellings, scopes.names);
      return;
    }
    const auto& fixed = *scopes.fixed_layout;
    const auto same_rows = [](auto view, const auto& rows) {
      return view.size() == rows.size() && (view.empty() || view.data() == rows.data());
    };
    RequireTree(fixed && same_rows(scopes.regions, fixed->regions) &&
        same_rows(scopes.spellings, fixed->spellings) && same_rows(scopes.names, fixed->names) &&
        scopes.occurrences.size() == fixed->occurrences.size(), Error::kOwnership);
    // Region and spelling tables are method-owned and already admitted.
    // Native header planning may publish a different occurrence table.
    decltype(result_.source_regions){}.swap(result_.source_regions);
    decltype(result_.source_spellings){}.swap(result_.source_spellings);
    decltype(result_.source_name_spellings){}.swap(result_.source_name_spellings);
    if (same_rows(scopes.occurrences, fixed->occurrences))
      decltype(result_.source_occurrences){}.swap(result_.source_occurrences);
    else
      copy(result_.source_occurrences, scopes.occurrences);
    result_.source_scope_layout = fixed;
  }
  void CheckCarriedProjection() {
    if (carried_.expressions.empty()) return;
    // A trial that modifies these private units falls back to ordinary JS
    // observations. It cannot borrow a different projection's effect bound.
    for (std::uint32_t i = 0; i < carried_.bindings.size(); ++i) {
      const SymbolId binding{i};
      const auto resolved = Resolve(binding);
      RequireTree(resolved.value < carried_.bindings.size(), Error::kBinding);
      if (resolved != binding && (carried_.bindings[i] || carried_.bindings[resolved.value]))
        return;
      const auto scopes = projection_.source_scopes.bindings;
      if (carried_.bindings[i] && i < scopes.size() &&
          std::holds_alternative<ProjectedBindingScope>(scopes[i])) return;
    }
    const auto present = [](const auto& rows, std::uint32_t i) {
      return !rows.empty() && bool(rows[i]);
    };
    for (std::uint32_t i = 0; i < carried_.expressions.size(); ++i) {
      const ExprId expression{i};
      if (const auto* read = std::get_if<SymbolExpr>(&tree_.expressions[i].expression)) {
        const auto binding = ResolveRead(expression, read->symbol);
        if (binding != read->symbol &&
            (carried_.bindings[read->symbol.value] || carried_.bindings[binding.value])) return;
        if (carried_.bindings[read->symbol.value] && projection_.ReadLiteral(expression, read->symbol))
          return;
      }
      if (carried_.Kind(expression) == CarriedRecoveryKind::kOrdinary) continue;
      if (present(projection_.replacements, i) || present(projection_.transports, i) ||
          present(projection_.transported_reads, i)) return;
    }
    for (std::uint32_t i = 0; i < carried_.statements.size(); ++i) {
      if (!carried_.statements[i]) continue;
      if (present(projection_.initializers, i) || present(projection_.declaration_completions, i) ||
          present(projection_.declaration_values, i) || present(projection_.undefined_stores, i) ||
          present(projection_.statement_values, i) || present(projection_.omitted, i) ||
          present(projection_.forwarded_values, i) || present(projection_.loop_declarations, i)) return;
    }
    carries_current_ = true;
  }
  CarriedRecoveryKind Carry(ExprId expression) const {
    return carries_current_ ? carried_.Kind(expression) : CarriedRecoveryKind::kOrdinary;
  }
  void CarriedEffect(Point point, SourceEffects effects) {
    auto& event = events_[point.value];
    event.carried_intrinsic = true;
    event.effects = effects;
    event.effect = effects.Evaluation();
  }
  void ProjectOriginalCells(FlowDominanceCache& topology) {
    auto& result=result_;
    if(!result.original||!result.original->cells) {
      decltype(result.original_cell_references){}.swap(result.original_cell_references);
      decltype(result.original_cell_units){}.swap(result.original_cell_units);return;
    }
    const auto& cells=*result.original->cells;
    Resize(result.original_cell_units,cells.bindings.size());
    // Verified allocation membership and successful state are separate from
    // the source marker. CellDeclarations established that marker while
    // matching the original control program, before any recovery projection.
    std::optional<OriginalCellIndex> local;
    const auto* index = projection_.checked_inputs ? projection_.checked_inputs->CellIndex() : nullptr;
    if (!index) index = &local.emplace(tree_, *result.original);
    const auto& allocations = index->allocations;
    std::pmr::vector<FlowUnitQuery> queries{&rows_};
    std::pmr::vector<std::size_t> selected{&rows_};
    for(std::size_t i=0;i<cells.bindings.size();++i) {
      result.original_cell_units[i].reset();const auto& cell=cells.bindings[i];
      RequireTree(cell.binding.value<result.bindings.size(),Error::kOwnership);
      const auto& binding=result.bindings[cell.binding.value];
      if(std::holds_alternative<analysis::EnvironmentId>(cell.storage.environment)) {
        if (!result.original->carried_slots.empty()) {
          const auto& slots = result.original->carried_slots;
          const auto carried = std::lower_bound(slots.begin(), slots.end(), CellId{static_cast<std::uint32_t>(i)},
              [](const auto& slot, CellId id) { return slot.cell < id; });
          if (carried != slots.end() && carried->cell.value == i) {
            if (carries_current_) {
              queries.push_back({cell.scope, cell.binding,
                                 result.statements[carried->declaration.value]});
              selected.push_back(i);
            }
            continue;
          }
        }
        if (!cell.activation || !cell.declaration || cell.declaration->value >= result.statements.size()) continue;
        const auto [operation, marker] = *cell.activation;
        const auto family = std::get<analysis::EnvironmentId>(cell.storage.environment);
        if (operation.value >= allocations.size() || allocations[operation.value] != family) continue;
        const auto& states = *result.original->environments;
        if (operation.value >= states.normal_after.size() ||
            states.normal_after[operation.value] != std::optional{cell.storage.environment}) continue;
        if (result.original->environment_renewal && !marker) {
          const auto& proof = result.original->environment_renewal->proof;
          const auto reset =
              std::lower_bound(proof.resets.begin(), proof.resets.end(),
                               std::pair{family.value, cell.storage.slot.value},
                               [](const auto& r, auto key) {
                                 return std::pair{r.family.value, r.slot} < key;
                               });
          if (reset != proof.resets.end() && reset->family == family &&
              reset->slot == cell.storage.slot.value) {
            queries.push_back({cell.scope, cell.binding,
                               result.statements[cell.declaration->value]});
            selected.push_back(i);
            continue;
          }
        }
        if (marker && marker->value >= result.statements.size()) continue;
        // TreeFlow checked the deferred declaration's scope and source
        // occurrences. Replay that scope's observed unit partition here.
        const auto reset = marker ? std::optional{result.statements[marker->value]} : std::nullopt;
        queries.push_back({cell.scope, cell.binding, reset}); selected.push_back(i);
      } else if(std::holds_alternative<EnclosingBindingLifetime>(binding.lifetime))
        result.original_cell_units[i]=FlowOriginalUnit{{},binding.lifetime,binding.allocation};
    }
    auto checked=AnalyzeFlowUnits(result,queries,&topology);
    if(const auto* error=std::get_if<Error>(&checked))throw *error;
    const auto& relations=std::get<FlowUnitRelations>(checked);
    for(std::size_t i=0;i<queries.size();++i) {
      if(relations.queries[i]!=FlowUnitRelation::kEquivalent)continue;
      const auto& binding=result.bindings[queries[i].current.value];
      result.original_cell_units[selected[i]]=FlowOriginalUnit{queries[i].original,binding.lifetime,binding.allocation,cells.bindings[selected[i]].activation};
    }
    ClearAndResize(result.original_cell_references,cells.references.size());
    if (index->accesses.empty()) return;
    struct ProjectedSite { FlowOptionalId<FlowReferenceId> read, write; };
    std::pmr::vector<ProjectedSite> projected_sites(index->sites.size(), &rows_);
    for (std::size_t i = 0; i < result.references.size(); ++i) {
      const auto& reference = result.references[i];
      const auto* site = std::get_if<ExprId>(&reference.site);
      if (!site) continue;
      RequireTree(site->value < index->sites.size(), Error::kOwnership);
      const auto& source = index->sites[site->value];
      const bool read = reference.kind == FlowReferenceKind::kRead;
      if ((read ? source.read : source.write) != reference.binding) continue;
      RequireTree(i < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      auto& target = projected_sites[site->value];
      auto& slot = read ? target.read : target.write;
      RequireTree(!slot, Error::kOwnership);
      slot = FlowReferenceId{static_cast<std::uint32_t>(i)};
    }
    for (const auto& access : index->accesses) {
      const auto i = access.operation.value;
      auto& current = result.original_cell_references[i];
      const auto& site = projected_sites[access.expression.value];
      current = access.load ? site.read : site.write;
      if (const auto* projected = FindFlowOriginalCellReference(result, {static_cast<std::uint32_t>(i)})) {
        if (i < result.original->operations.size() && result.original->operations[i].initialized_capture_read) {
          auto& event = result.events[projected->point.value];
          RequireTree(event.kind == FlowEventKind::kRead && event.read == projected->binding, Error::kBinding);
          event.initialized_capture_read = true;
        }
      } else current.reset();
    }
  }
  void ProjectOriginalCatchUnits(FlowDominanceCache& topology) {
    auto& result=result_;
    if(!result.original||result.original->catches.empty())return;
    std::pmr::vector<FlowUnitQuery> queries{&rows_};
    std::pmr::vector<std::size_t> definitions{&rows_};
    for(std::size_t i=0;i<result.definitions.size();++i) {
      auto& definition=result.definitions[i];
      if(!definition.original_catch)continue;
      const auto& caught=*definition.original_catch;
      RequireTree(caught.body.value<tree_.statements.size()&&definition.catch_entry.has_value(),Error::kOwnership);
      const auto* body=std::get_if<BlockStmt>(&tree_.statements[caught.body.value].statement);
      RequireTree(body!=nullptr,Error::kOwnership);
      // Build(BlockStmt) enters this catch's scope before initializing its
      // parameter. The handler entry is its dispatch port, not a separate
      // lexical allocation. Compare against the scope's resets so an
      // unchanged lifetime can be proved without a complete capture census.
      queries.push_back({body->scope, definition.binding, {}});
      definitions.push_back(i);
    }
    auto analyzed=AnalyzeFlowUnits(result,queries,&topology);
    if(const auto* error=std::get_if<Error>(&analyzed))throw *error;
    const auto& relations=std::get<FlowUnitRelations>(analyzed);
    for(std::size_t i=0;i<queries.size();++i) {
      if(relations.queries[i]!=FlowUnitRelation::kEquivalent)
        result.definitions[definitions[i]].original_catch=nullptr;
    }
  }
  void ProjectCarriedActions() {
    if (!carries_current_) return;
    auto& result = result_;
    const auto& original = *result.original;
    using Kind = OriginalCarriedAccessKind;
    for (std::uint32_t i = 0; i < original.carried_accesses.size(); ++i) {
      const auto& access = original.carried_accesses[i];
      if (!access || access->kind == Kind::kGuard || FindOriginalActionRegion(original, {i})) continue;
      const auto occurrence = carried_.actions[i];
      if (!occurrence || !result.actions[occurrence->value]) continue;
      if ((access->kind == Kind::kLoad || access->kind == Kind::kSnapshot ||
           access->kind == Kind::kStore) && !FindFlowOriginalCellReference(result, {i})) continue;
      const auto& action = *result.actions[occurrence->value];
      const auto normal = result.normal_exits[access->expression.value];
      if (normal) result.original_actions[i] = FlowOriginalAction{action.before, normal, action.exceptions};
    }
    // Multiple slots can reset at one physical allocation. Use the real
    // statement order and contiguous successful source actions to map the
    // whole allocation. An omitted/relocated reset withdraws this route.
    const auto& seeds = original.carried_seeds;
    for (std::size_t first = 0; first < seeds.size();) {
      const auto allocation = seeds[first].allocation;
      std::size_t last = first;
      std::optional<FlowPoint> start, end;
      std::optional<FlowExceptionContext> exceptions;
      bool available = true;
      do {
        const auto statement = seeds[last++].statement;
        const auto expression = std::get<ExpressionStmt>(tree_.statements[statement.value].statement).expression;
        const auto& action = result.actions[expression.value];
        if (!action || (end && *end != result.statements[statement.value]) ||
            (exceptions && (exceptions->thrown != action->exceptions.thrown ||
                            exceptions->finalizer != action->exceptions.finalizer))) {
          available = false;
          continue;
        }
        if (!start) start = action->before;
        end = action->normal;
        exceptions = action->exceptions;
      } while (last < seeds.size() && seeds[last].allocation == allocation);
      if (available && start && end)
        result.original_actions[allocation.value] = FlowOriginalAction{*start, *end, *exceptions};
      first = last;
    }
  }
  void RecordYieldThrowRelay(StmtId wrapper, const Context& context) {
    if (!result_.original || result_.original->yield_throw_relays.empty()) return;
    const auto& relays = result_.original->yield_throw_relays;
    const auto relay = std::ranges::lower_bound(relays, wrapper,
        [&](auto a, auto b) { return a < b; }, &OriginalYieldThrowRelay::wrapper);
    if (relay == relays.end() || relay->wrapper != wrapper) return;
    if (!PreservesYieldThrowRelay(projection_, *relay)) return;
    Append(yield_throw_entries_, {result_.statements[relay->handler.value], context.Exceptions()});
  }
  void ProjectOriginal(FlowDominanceCache& topology) {
    auto& result=result_;
    ProjectOriginalCells(topology);
    ProjectOriginalCatchUnits(topology);
    ProjectCarriedActions();
    result.carried_opaque_values = std::move(carried_.opaque_values);
    const bool controls = base_ ? !base_->controls.empty() :
        result.original && std::ranges::any_of(result.original->operations, [](const auto& op) {
          return op.life == analysis::ValueLife::kLive && op.control;
        });
    if (controls) ClearAndResize(result.original_controls, result.original->operations.size());
    else decltype(result.original_controls){}.swap(result.original_controls);
    for (std::size_t n = 0; n < (base_ ? base_->controls.size() : result.original_controls.size()); ++n) {
      const auto i = base_ ? base_->controls[n].value : n;
      auto& occurrence = result.original_controls[i];
      const auto& operation = result.original->operations[i];
      if (!base_ && (operation.life != analysis::ValueLife::kLive || !operation.control)) continue;
      const auto& input=*operation.control;
      RequireTree(input.expression.value<result.normal_exits.size(),Error::kOwnership);
      if(const auto normal=result.normal_exits[input.expression.value])
        occurrence=FlowOriginalControl{input.expression,result_.expressions[input.expression.value],*normal,input.kind,input.test};
    }
    Resize(result.original_regions,result.original?result.original->action_regions.size():0);
    for(std::size_t i=0;i<result.original_regions.size();++i) {
      auto& current=result.original_regions[i];current.reset();
      const auto& region=result.original->action_regions[i];
      if(FindOriginalActionRegion(*result.original,region.entry)!=&region)continue;
      RequireTree(region.expression.value<result.actions.size(),Error::kOwnership);
      const auto& native=result.actions[region.expression.value];
      if (region.kind == OriginalReadKind::kInitializerReceiver) continue;
      if (region.kind == OriginalReadKind::kCarriedCapture) {
        if (!carries_current_ || !native || region.entry.value >= carried_.actions.size()) continue;
        const auto read = carried_.actions[region.entry.value];
        const auto* reference = FindFlowOriginalCellReference(result, region.entry);
        const auto* choice = std::get_if<ConditionalExpr>(&tree_.expressions[region.expression.value].expression);
        if (!read || !reference || !choice || reference->binding != region.reference ||
            reference->site != FlowReferenceSite{*read} || !result.actions[read->value] ||
            !result.actions[choice->consequent.value]) continue;
        const auto& sample = *result.actions[read->value];
        const auto& fail = *result.actions[choice->consequent.value];
        if (sample.before != reference->point ||
            native->exceptions.thrown != fail.exceptions.thrown ||
            native->exceptions.finalizer != fail.exceptions.finalizer) continue;
        current = FlowAction{sample.before, native->normal, fail.exceptions};
        continue;
      }
      // Use the common reference event, not a syntactic SymbolExpr or the old
      // plan's binding. Literal/read/alias/transport candidates must reprove
      // the same external unit before borrowing this composition's facts.
      if(native&&result.events[native->before.value].kind==FlowEventKind::kRead) {
        const auto binding=result.events[native->before.value].read;
        if(binding) {
          switch (region.kind) {
            case OriginalReadKind::kModule:
              if (region.reference && projection_.cells->SameModuleUnit(*region.reference,*binding)) current=native;
              break;
            case OriginalReadKind::kCapture:
              if (const auto* reference = FindFlowOriginalCellReference(result, region.entry);
                  reference && reference->binding == *binding && reference->site == FlowReferenceSite{region.expression}) current=native;
              break;
            case OriginalReadKind::kCarriedCapture:
            case OriginalReadKind::kInitializerReceiver: throw Error::kOwnership;
          }
        }
      }
    }
    if(result.original) for(const auto& port:result.original->notifications) {
      RequireTree(port.notification.value<result.original_actions.size()&&port.statement.value<statement_notifications_.size()&&statement_notifications_[port.statement.value],Error::kOwnership);
      RequireTree(!result.original_actions[port.notification.value],Error::kOwnership);
      result.original_actions[port.notification.value]=statement_notifications_[port.statement.value];
    }
    std::pmr::vector<std::uint8_t> numeric_operations{&rows_};
    if (result.original && !result.original->numeric_updates.empty()) {
      std::pmr::vector<std::optional<std::size_t>> native{&rows_};
      native.resize(tree_.expressions.size());
      numeric_operations.resize(result.original->operations.size());
      for (std::size_t i=0;i<result.numeric_updates.size();++i) {
        const auto expression=result.numeric_updates[i].expression;
        RequireTree(!native[expression.value],Error::kOwnership);native[expression.value]=i;
      }
      for (const auto& original:result.original->numeric_updates) {
        RequireTree(original.expression.value<native.size(),Error::kOwnership);
        for (const auto op:{original.conversion,original.update}) {
          RequireTree(op.value<numeric_operations.size()&&!numeric_operations[op.value],Error::kOwnership);
          numeric_operations[op.value]=1;
        }
        RequireTree(result.original->operations[original.conversion.value].intrinsic_expression==original.expression,
            Error::kOwnership);
        const auto at=native[original.expression.value];
        if (!at) continue; // Removing/replacing the update withdraws both ports.
        const auto& current=result.numeric_updates[*at];
        RequireTree(current.syntax.symbol==original.syntax.symbol &&
            current.syntax.direction==original.syntax.direction && current.syntax.result==original.syntax.result,
            Error::kOwnership);
        RequireTree(!result.original_actions[original.conversion.value]&&!result.original_actions[original.update.value],
            Error::kOwnership);
        result.original_actions[original.conversion.value]=FlowOriginalAction{
            current.conversion.before,current.conversion.normal,current.conversion.exceptions};
        // The arithmetic result is available after its private scratch write,
        // not at the old-value conversion's successful completion.
        result.original_actions[original.update.value]=FlowOriginalAction{
            current.calculation.before,current.set.normal,current.calculation.exceptions};
      }
    }
    if(result.original && !result.original->member_updates.empty()) {
      std::pmr::vector<std::optional<std::size_t>> native{&rows_};
      native.resize(tree_.expressions.size());
      for(std::size_t i=0;i<result.member_updates.size();++i) {
        RequireTree(!native[result.member_updates[i].expression.value],Error::kOwnership);
        native[result.member_updates[i].expression.value]=i;
      }
      for(const auto& original:result.original->member_updates) {
        const auto at=native[original.expression.value];
        if(!at)continue; // A recovery replacement withdraws its physical ports.
        const auto& current=result.member_updates[*at];
        RequireTree(current.syntax==original.syntax,Error::kOwnership);
        for(const auto& port:original.proof.ports) {
          std::optional<FlowAction> action;
          switch(port.phase) {
            case MemberUpdatePhase::kGet:action=current.get;break;
            case MemberUpdatePhase::kToNumeric:action=current.conversion;break;
            case MemberUpdatePhase::kOperation:
              action=current.calculation;
              if(current.conversion && !original.proof.conversion)action->before=current.conversion->before;
              break;
            case MemberUpdatePhase::kSet:action=current.set;break;
          }
          RequireTree(action && !result.original_actions[port.operation.value],Error::kOwnership);
          result.original_actions[port.operation.value]=FlowOriginalAction{action->before,action->normal,action->exceptions};
        }
      }
    }
    // Publish each native action once. Phase and exception consumers use this
    // same index; they must not independently guess an action from an anchor.
    std::pmr::vector<const FlowDerivedConstruction*> derived{&rows_};
    if (tree_.derived_protocol && result.original) {
      derived.resize(tree_.expressions.size());
      for (const auto& native : result.derived_constructions) {
        RequireTree(!derived[native.expression.value], Error::kOwnership);
        derived[native.expression.value] = &native;
      }
      for (std::size_t i = 0; i < result.original->operations.size(); ++i) {
        const auto& raw = result.original->operations[i];
        if (raw.evidence.Read().derived_construction) {
          const auto expression = *raw.evidence.Read().derived_construction;
          if (!derived[expression.value]) continue;
          const auto& action = derived[expression.value]->construction;
          result.original_actions[i] = FlowOriginalAction{
              action.before, action.normal, action.exceptions};
        }
        if (raw.evidence.Read().derived_binding) {
          const auto range = *raw.evidence.Read().derived_binding;
          RequireTree(
              range.first <= result.original->derived_bindings.size() &&
                  range.count <=
                      result.original->derived_bindings.size() - range.first,
              Error::kOwnership);
          bool complete = true;
          for (const auto expression :
               std::span(result.original->derived_bindings)
                   .subspan(range.first, range.count)) {
            RequireTree(expression.value < derived.size(), Error::kOwnership);
            complete &= derived[expression.value] != nullptr;
          }
          if (!complete) continue;
          for (const auto expression :
               std::span(result.original->derived_bindings)
                   .subspan(range.first, range.count)) {
            Append(result.derived_bindings,
                   FlowDerivedBinding{analysis::OpId{static_cast<unsigned>(i)},
                                      derived[expression.value]->binding});
          }
          if (range.count == 1) {
            const auto& action =
                derived[result.original->derived_bindings[range.first].value]
                    ->binding;
            result.original_actions[i] = FlowOriginalAction{
                action.before, action.normal, action.exceptions};
          }
        }
      }
    }
    for(std::size_t i=0;i<result.original_actions.size();++i) {
      const auto& operation=result.original->operations[i];
      if(operation.life!=analysis::ValueLife::kLive)continue;
      auto& current=result.original_actions[i];
      if (!numeric_operations.empty()&&numeric_operations[i]) continue;
      if (i < result.original->carried_accesses.size() && result.original->carried_accesses[i]) continue;
      if (operation.evidence.Read().derived_construction || operation.evidence.Read().derived_binding) continue;
      if(result.original->cells&&result.original->cells->references[i]&&
          !FindFlowOriginalCellReference(result,analysis::OpId{static_cast<std::uint32_t>(i)})) {
        // A known value can replace a read without executing that cell access.
        // Keep value provenance separate; it cannot lend a physical Before or
        // exception route to a different unit, literal or omitted write.
        current.reset();continue;
      }
      if(operation.statement_kind&&operation.statement) {
        RequireTree(operation.statement->value<statement_actions_.size(),Error::kOwnership);
        if(const auto& action=statement_actions_[operation.statement->value];action&&action->kind==*operation.statement_kind)
          {RequireTree(!current,Error::kOwnership);current=action->action;}
      } else if(operation.evidence.Read().intrinsic_property) {
        RequireTree(operation.evidence.Read().intrinsic_property->value<result.property_initializers.size(),Error::kOwnership);
        if(const auto& action=result.property_initializers[operation.evidence.Read().intrinsic_property->value]) {
          RequireTree(!current,Error::kOwnership);
          current=FlowOriginalAction{action->before,action->normal,action->exceptions};
        }
      } else if(operation.intrinsic_expression) {
        if(operation.completion==OriginalCompletionBoundary::kUnmodeled)continue;
        RequireTree(operation.intrinsic_expression->value<result.actions.size(),Error::kOwnership);
        if(const auto& action=result.actions[operation.intrinsic_expression->value]) {
          RequireTree(!current,Error::kOwnership);
          auto normal=std::optional{action->normal};
          // A separately verified value projection may complete later than
          // its intrinsic. Allocation owns identity at its own success, while
          // conversion staging owns its separately verified projected result.
          switch(operation.completion) {
            case OriginalCompletionBoundary::kProjectedResult:
              if(const auto value=FindOriginalResult(*result.original,analysis::OpId{static_cast<unsigned>(i)})) {
                RequireTree(value->expression.value<result.normal_exits.size(),Error::kOwnership);
                normal=result.normal_exits[value->expression.value];
              }
              break;
            case OriginalCompletionBoundary::kIntrinsicAction:break;
            case OriginalCompletionBoundary::kInvocationBinding:case OriginalCompletionBoundary::kUnmodeled:throw Error::kOwnership;
          }
          if(operation.exceptional==analysis::ExceptionalCompletion::kAlwaysThrow)normal.reset();
          current=FlowOriginalAction{action->before,normal,action->exceptions};
        }
      }
    }
    if(result.invocation_values.empty())decltype(result.original_invocations){}.swap(result.original_invocations);
    ClearAndResize(result.original_invocations,result.original&&!result.invocation_values.empty()?result.original->operations.size():0);
    // Signature creation survives a removed body read. Record its relationship
    // independently; never lend the read's physical completion to allocation.
    // The relation consumes membership only, never the definition ID.
    std::pmr::vector<std::uint8_t> invocation_parameters{&rows_};
    if(result.original&&!result.invocation_values.empty()) {
      invocation_parameters.resize(tree_.parameters.size());
      for(const auto& value:result.invocation_values){invocation_parameters[value.parameter.value]=1;}
    }
    const auto invocation_count = base_ && !result.original_invocations.empty()
        ? base_->invocations.size() : result.original_invocations.size();
    for (std::size_t n = 0; n < invocation_count; ++n) {
      const auto i = base_ ? base_->invocations[n].value : n;
      auto& relation = result.original_invocations[i];
      const auto& operation = result.original->operations[i];
      if (!base_ && (operation.life != analysis::ValueLife::kLive ||
          operation.completion != OriginalCompletionBoundary::kInvocationBinding)) continue;
      const auto parameter=operation.evidence.Read().invocation_parameter;
      if(parameter&&parameter->value<invocation_parameters.size()&&invocation_parameters[parameter->value])relation=parameter;
    }
    if(result.original)for(const auto& original:result.original->enumerations) {
      RequireTree(original.statement.value<result.enumerations.size() && result.enumerations[original.statement.value],Error::kOwnership);
      const auto& port=*result.enumerations[original.statement.value];
      const auto key=result.events[port.key_commit.value].definition;
      RequireTree(key && result.definitions[key->value].enumeration &&
          result.definitions[key->value].enumeration->statement==original.statement,Error::kOwnership);
      result.definitions[key->value].enumeration->original=original.original.key;
      result.original_actions[original.original.acquisition.operation.value]=FlowOriginalAction{port.acquire_before,port.acquire_commit,{port.thrown,port.finalizer}};
      result.original_actions[original.original.advance.operation.value]=FlowOriginalAction{port.next_before,port.next_commit,{port.thrown,port.finalizer}};
      result.original_actions[original.original.key.decision.value]=FlowOriginalAction{port.done,port.done,{port.thrown,port.finalizer}};
    }
    if (result.original && !result.original->class_initializations.empty()) {
      std::pmr::vector<const FlowClassInitialization*> classes{&rows_};
      classes.resize(tree_.expressions.size());
      for (const auto& port : result.class_initializations) {
        RequireTree(port.expression.value < classes.size() &&
                        !classes[port.expression.value],
                    Error::kOwnership);
        classes[port.expression.value] = &port;
      }
      for (const auto& original : result.original->class_initializations) {
        RequireTree(original.expression.value < classes.size() &&
                        classes[original.expression.value],
                    Error::kOwnership);
        const auto& native = *classes[original.expression.value];
        for (const auto& port : original.ports) {
          RequireTree(port.operation.value < result.original_actions.size(),
                      Error::kOwnership);
          switch (port.kind) {
            case ClassInitializationPortKind::kClassInnerInitialize:
              // This raw store is the certified inner port. A source cache
              // may materialize the class later; the independent verifier
              // checks its actual definition, value identity and private unit.
              // Its operand-evaluation entry is not the internal Commit.
              result.original_actions[port.operation.value] =
                  FlowOriginalAction{native.inner, native.before,
                                     native.exceptions};
              break;
            case ClassInitializationPortKind::kStaticInitializeBefore:
              RequireTree(!result.original_actions[port.operation.value],
                          Error::kOwnership);
              result.original_actions[port.operation.value] =
                  FlowOriginalAction{native.before, native.commit,
                                     native.exceptions};
              break;
            case ClassInitializationPortKind::kStaticInitializeCommit:
            case ClassInitializationPortKind::kPublicPublish:
            case ClassInitializationPortKind::kCompletedClass:
              break;
          }
        }
      }
    }
    ProjectObjectInstallationActions(tree_, result);
    const auto receiver_result = [&](const OriginalActionRegion& region) -> std::optional<FlowOriginalResult> {
      if (region.kind != OriginalReadKind::kInitializerReceiver) return {};
      const auto* receiver = std::get_if<ThisExpr>(&tree_.expressions[region.expression.value].expression);
      const auto normal = result.normal_exits[region.expression.value];
      if (!receiver || receiver->owner != tree_.owner || !normal) return {};
      return FlowOriginalResult{region.expression, result.expressions[region.expression.value], *normal};
    };
    Resize(result.original_phases,result.original?result.original->phases.size():0);
    for(std::size_t i=0;i<result.original_phases.size();++i) {
      auto& point=result.original_phases[i];point.reset();
      const auto& phase=result.original->phases[i];
      if(!phase.operation)continue;
      RequireTree(phase.operation->value<result.original->operations.size(),Error::kOwnership);
      const auto& operation=result.original->operations[phase.operation->value];
      if(operation.life!=analysis::ValueLife::kLive)continue;
      const auto& action=result.original_actions[phase.operation->value];
      if (operation.evidence.Read().derived_binding && operation.evidence.Read().derived_binding->count > 1) {
        // All alternatives must still exist. A later consumer requiring one
        // physical point must conservatively refuse this sum of native ports.
        const auto first = std::lower_bound(
            result.derived_bindings.begin(), result.derived_bindings.end(),
            *phase.operation, [](const auto& binding, auto operation) {
              return binding.guard < operation;
            });
        const auto last = std::upper_bound(
            first, result.derived_bindings.end(), *phase.operation,
            [](auto operation, const auto& binding) {
              return operation < binding.guard;
            });
        if (std::size_t(last - first) == operation.evidence.Read().derived_binding->count &&
            phase.phase != analysis::ExceptionPhase::kCatch)
          point = FlowDerivedBindingPhase{*phase.operation};
        continue;
      }
      if(operation.evidence.Read().initialized_guard) {
        if(phase.phase!=analysis::ExceptionPhase::kCatch&&FindFlowOriginalGuard(result,*phase.operation))
          point=FlowGuardPhase{*phase.operation};
        continue;
      }
      if(operation.completion==OriginalCompletionBoundary::kInvocationBinding) {
        if(phase.phase!=analysis::ExceptionPhase::kCatch&&!result.original_invocations.empty())
          if(const auto parameter=result.original_invocations[phase.operation->value])point=FlowInvocationPhase{*parameter};
        continue;
      }
      if(const auto* region=FindOriginalActionRegion(*result.original,*phase.operation)) {
        const auto id=*result.original->action_region_members[phase.operation->value];
        if (const auto receiver = receiver_result(*region)) {
          // This is a pure value boundary. No action or exception route is
          // available for exception staging, forwarding or iterator cleanup.
          if (phase.phase == analysis::ExceptionPhase::kBefore && *phase.operation == region->entry)
            point = receiver->entry;
          if (phase.phase == analysis::ExceptionPhase::kCommit && *phase.operation == region->exit)
            point = receiver->normal;
        } else if(const auto& native=result.original_regions[id.value]) {
          if(phase.phase==analysis::ExceptionPhase::kBefore&&*phase.operation==region->entry)point=native->before;
          else if(phase.phase==analysis::ExceptionPhase::kCommit&&*phase.operation==region->exit)point=native->normal;
          else if(phase.phase!=analysis::ExceptionPhase::kCatch)point=FlowRegionPhase{id};
        }
        continue;
      }
      // Pure equations preserve a captured input and a possibly partial path.
      // They cover no physical source action, store, exception or selected
      // result. The raw effect contract proves collapsing Before/Commit is
      // inert; the current occurrence and test retain execution conditions.
      if(phase.phase!=analysis::ExceptionPhase::kCatch&&operation.control&&operation.control->test&&
          operation.normal==analysis::LanguageEffect::kNone&&operation.before_throw==analysis::LanguageEffect::kNone&&
          operation.exceptional==analysis::ExceptionalCompletion::kImpossible&&
          FindFlowOriginalControl(result,*phase.operation)) {
        RequireTree(!action,Error::kOwnership);
        point=FlowControlPhase{*phase.operation};continue;
      }
      switch(phase.phase) {
        case analysis::ExceptionPhase::kBefore:
          if(action)point=action->before;
          break;
        case analysis::ExceptionPhase::kCommit:
          if(action) {if(action->normal)point=*action->normal;}
          else if(operation.result_expression&&!operation.intrinsic_expression&&!operation.evidence.Read().intrinsic_property&&operation.completion!=OriginalCompletionBoundary::kInvocationBinding) {
            RequireTree(operation.result_expression->value<result.normal_exits.size(),Error::kOwnership);
            if(const auto normal=result.normal_exits[operation.result_expression->value])point=*normal;
          }
          break;
        case analysis::ExceptionPhase::kCatch:break;
      }
    }
    for(const auto& definition:result.definitions) {
      if(!definition.original_catch||!definition.catch_entry)continue;
      const auto handler=definition.original_catch->handler;
      if(handler.value<result.original_phases.size()&&result.original->phases[handler.value].phase==analysis::ExceptionPhase::kCatch)
        result.original_phases[handler.value]=definition.catch_entry;
    }
    Resize(result.original_handlers,result.original_phases.size());
    for(std::size_t i=0;i<result.original_handlers.size();++i) {
      result.original_handlers[i]=
          FindOriginalPhase(result,analysis::WorkBlockId{static_cast<std::uint32_t>(i)},analysis::ExceptionPhase::kCatch)?
          FlowOriginalRouteCoverage::kComplete:FlowOriginalRouteCoverage::kUnmodeled;
    }
    Resize(result.original_exceptions,result.original_phases.empty()?0:result.original->exceptional_exits.size());
    ClearAndResize(result.original_exception_evaluations,result.original_exceptions.size());
    const auto close_exclusions = result.original && result.original->iterations ?
        std::span<const std::uint8_t>(result.original->iterations->view.excluded_close_throws) :
        std::span<const std::uint8_t>{};
    RequireTree(close_exclusions.empty() || close_exclusions.size() == result.original_exceptions.size(),
        Error::kOwnership);
    std::ranges::sort(yield_throw_entries_, [&](const auto& a, const auto& b) {
      return a.incoming < b.incoming;
    });
    auto frame_exits = tree_.close_frame_selection && tree_.close_frame_selection->live
        ? std::span<const std::uint32_t>(tree_.close_frame_selection->live->exits)
        : std::span<const std::uint32_t>{};
    for(std::size_t i=0;i<result.original_exceptions.size();++i) {
      const bool frame_exit = !frame_exits.empty() && frame_exits.front() == i;
      if (frame_exit) frame_exits = frame_exits.subspan(1);
      auto& route=result.original_exceptions[i];route.reset();
      const auto& exit=result.original->exceptional_exits[i];
      RequireTree(exit.op.value<result.original->operations.size(),Error::kOwnership);
      const auto& operation=result.original->operations[exit.op.value];
      if(operation.life!=analysis::ValueLife::kLive)continue;
      if (!close_exclusions.empty() && close_exclusions[i]) {
        route = FlowExcludedCloseFailure{};
        continue;
      }
      if (operation.private_array_cursor) {
        route=FlowExcludedArrayCursorFailure{};continue;
      }
      if (operation.initialized_receiver_check) {
        route = FlowExcludedReceiverCheckFailure{};
        continue;
      }
      const auto& enumeration = result.original->enumeration_operations;
      if (!enumeration.empty() && enumeration[exit.op.value] &&
          enumeration[exit.op.value]->role == ForInRole::kDoneTest) {
        route = FlowExcludedEnumerationTestFailure{};
        continue;
      }
      if (result.original->iterations) {
        const auto& operation = result.original->iterations->operations[exit.op.value];
        if (operation && operation->role == ForOfRole::kYieldReturnDispatch) {
          route = FlowExcludedYieldReturnTestFailure{};
          continue;
        }
      }
      if(!result.original->exception_causes.empty()&&
          result.original->exception_causes[i]==analysis::ExceptionCause::kResourceExhaustion) {
        // The input adapter proves the cause; the explicit source contract
        // excludes this completion. No current physical action is asserted,
        // and all ordinary source failures still need their own correspondence.
        route=FlowExcludedResourceFailure{};continue;
      }
      auto action=result.original_actions[exit.op.value];
      auto before=FindOriginalPhase(result,operation.block,analysis::ExceptionPhase::kBefore,exit.op);
      bool region_evaluation = false;
      if(const auto* region=FindOriginalActionRegion(*result.original,exit.op)) {
        const auto id=*result.original->action_region_members[exit.op.value];
        if(const auto& native=result.original_regions[id.value]) {
          // The adapter proved that the native action implements every member
          // completion. This maps its exception route, not an interior VM state.
          action=FlowOriginalAction{native->before,native->normal,native->exceptions};before=native->before;
          region_evaluation = true;
          if (region->kind == OriginalReadKind::kCarriedCapture && exit.op == region->exit) {
            const auto& choice = std::get<ConditionalExpr>(tree_.expressions[region->expression.value].expression);
            const auto& fail = result.actions[choice.consequent.value];
            RequireTree(fail.has_value(), Error::kOwnership);
            before = fail->before;
            result.original_exception_evaluations[i] = *before;
          }
        }
      }
      if (!action) {
        action = FindClassMemberExceptionAction(result, exit.op);
        if (action) before = action->before;
      }
      const auto target=exit.handler?FindOriginalPhase(result,exit.handler->entry,analysis::ExceptionPhase::kCatch):std::optional{result.terminal};
      if(target)if(const auto input=FindFlowOriginalNumberIdentity(result,exit.op)) {
        // A proved Number identity has no native conversion action. Preserve
        // its value/completion dependencies just as on forwarded cleanup routes.
        route=FlowExcludedNumberFailure{input->expression,input->input,*target};continue;
      }
      if(target)if(const auto input=FindFlowOriginalGuard(result,exit.op)) {
        // The frame replay rechecks the projected GetValue and its abrupt edge.
        // Retain that occurrence until marker placement can consume the proof.
        if (frame_exit) result.original_exception_evaluations[i] = input->entry;
        route=FlowExcludedGuardFailure{input->expression,input->entry,*target};continue;
      }
      // Match the original handler after any checked private rethrow. An
      // imported region has no finally and cannot enter a different cleanup.
      if (before && target && action && !action->exceptions.finalizer) {
        const auto physical = action->exceptions.thrown;
        if (physical == *target) {
          route = FlowOriginalException{*before, *target};
          // Frame replay needs the region's native occurrence when there is
          // no individual action to check for this absorbed VM operation.
          if (frame_exit && region_evaluation && !result.original_actions[exit.op.value])
            result.original_exception_evaluations[i] = *before;
        } else if (!yield_throw_entries_.empty()) {
          const auto relay = std::ranges::lower_bound(yield_throw_entries_, physical,
              [&](auto a, auto b) { return a < b; }, &YieldThrowEntry::incoming);
          if (relay != yield_throw_entries_.end() && relay->incoming == physical &&
              relay->outside.thrown == *target && !relay->outside.finalizer)
            route = FlowOriginalException{*before, *target, physical};
        }
      }
      if(exit.handler&&!route) {
        RequireTree(exit.handler->entry.value<result.original_handlers.size(),Error::kOwnership);
        result.original_handlers[exit.handler->entry.value]=FlowOriginalRouteCoverage::kUnmodeled;
      }
    }
    ClearAndResize(result.original_results, result.original ? result.original->operations.size() : 0);
    for (std::size_t n = 0; n < (base_ ? base_->results.size() : result.original_results.size()); ++n) {
      const auto i = base_ ? base_->results[n].operation.value : n;
      auto& occurrence = result.original_results[i];
      std::optional<OriginalResult> local;
      if (!base_) {
        if (i < result.original->carried_accesses.size() && result.original->carried_accesses[i] &&
            result.original->carried_accesses[i]->kind == OriginalCarriedAccessKind::kSnapshot) continue;
        local = FindOriginalResult(*result.original, analysis::OpId{static_cast<std::uint32_t>(i)});
        if (!local) continue;
      }
      const auto* original = base_ ? &base_->results[n].value : &*local;
      if (original->value.value < result.carried_opaque_values.size() &&
          result.carried_opaque_values[original->value.value]) continue;
      const auto& operation=result.original->operations[i];
      if((operation.intrinsic_expression||operation.evidence.Read().intrinsic_property)&&!result.original_actions[i])continue;
      if(operation.completion==OriginalCompletionBoundary::kInvocationBinding&&(result.original_invocations.empty()||!result.original_invocations[i]))continue;
      const auto expression=original->expression;
      if(const auto* region = FindOriginalActionRegion(*result.original,analysis::OpId{static_cast<std::uint32_t>(i)})) {
        const auto id=*result.original->action_region_members[i];
        if(!result.original_regions[id.value] && !receiver_result(*region))continue;
      }
      RequireTree(expression.value<result.normal_exits.size(),Error::kOwnership);
      const auto normal=original->commit&&operation.completion!=OriginalCompletionBoundary::kInvocationBinding?FindOriginalPhase(result,*original->commit,analysis::ExceptionPhase::kCommit,
          original->commit_owner):result.normal_exits[expression.value];
      if(normal)occurrence=FlowOriginalResult{expression,result_.expressions[expression.value],*normal};
    }
    ClearAndResize(result.original_effects,result.original?tree_.expressions.size():0);
    if (result.original) for (std::size_t n = 0; n < (base_ ? base_->effects.size() : result.original->operations.size()); ++n) {
      const auto i = base_ ? base_->effects[n].value : n;
      const auto& operation = result.original->operations[i];
      if (!base_ && (operation.life != analysis::ValueLife::kLive || !operation.intrinsic_expression)) continue;
      if(!result.original_actions[i])continue;
      if(result.original->cells&&result.original->cells->references[i]&&
          !FindFlowOriginalCellReference(result,analysis::OpId{static_cast<std::uint32_t>(i)}))continue;
      // An imported phased action must have its own Before correspondence.
      // Ordinary SSA has no phase table. This obligation excludes borrowing
      // a result/control anchor to suppress a native intrinsic's effects.
      if(!result.original->phases.empty()&&!FindOriginalPhase(result,operation.block,analysis::ExceptionPhase::kBefore,
          analysis::OpId{static_cast<std::uint32_t>(i)}))continue;
      RequireTree(operation.intrinsic_expression->value<result.original_effects.size(),Error::kOwnership);
      auto& effects=result.original_effects[operation.intrinsic_expression->value];
      const SourceEffects proof{operation.normal,operation.before_throw,operation.exceptional};
      effects=effects?IntersectSourceEffects(*effects,proof):proof;
    }
  }
  template<class T, class Alloc> void Resize(std::vector<T, Alloc>& values,std::size_t count) {
    if(count>values.capacity()) values.reserve(count);
    values.resize(count);
  }
  template<class T> void ClearAndResize(std::vector<T>& values, std::size_t count) {
    // Drop contents from a previous projection before any reserve. Fresh
    // slots are initialized by resize.
    if (!values.empty()) {
      values.clear();
    }
    Resize(values, count);
  }
  void WriteAction(const FlowDefinition& definition,FlowAction native) {
    // Action correspondence belongs only to checked physical writes. Do not
    // enlarge every scalar definition or retain an unconsumed native copy.
    if(result_.original_actions.empty()||!definition.original)return;
    const auto* saved=std::get_if<OriginalSavedDefinition>(&definition.original->origin);
    const auto* operation=saved?std::get_if<analysis::OpId>(&saved->placement):nullptr;
    if(!operation||operation->value>=result_.original_actions.size())return;
    const auto& checked = result_.original->carried_accesses;
    if (operation->value < checked.size() && checked[operation->value]) return;
    const auto& original=result_.original->operations[operation->value];
    // A staged value does not own a physical write. Match the independently
    // checked commit identity, preserving assignment-backed declarations.
    if(original.life!=analysis::ValueLife::kLive||!original.write||definition.WriteSite()!=original.write)return;
    // A source occurrence/value does not prove the external unit being written.
    // Read and write actions consume the same canonical alias identity census;
    // lexical activation identity is checked separately by ProjectOriginalCells.
    const auto binding=definition.original->binding;
    if(projection_.cells->ModuleUnit(binding)&&
        !projection_.cells->SameModuleUnit(binding,definition.binding))return;
    auto& action=result_.original_actions[operation->value];RequireTree(!action,Error::kOwnership);
    action=FlowOriginalAction{native.before,native.normal,native.exceptions};
  }
  template<class T, class Alloc> void Append(std::vector<T, Alloc>& values,T value) {
    // Grow geometrically for generated actions beyond the initial estimate.
    if(values.size()==values.capacity()) {
      constexpr std::size_t growth=2;
      RequireTree(values.size()<values.max_size(),Error::kResourceLimit);
      const auto capacity=values.capacity()?values.capacity()>values.max_size()/growth?
          values.max_size():values.capacity()*growth:1;
      values.reserve(capacity);
    }
    values.push_back(std::move(value));
  }
  // Physical IDs follow emission order. Never interpret a retired row as
  // an input. Reset its links before comparing the complete event payload,
  // including all proof and completion fields. Splice links only via Link.
  void PlaceEvent(const FlowEvent& event) {
    if (event_cursor_ == events_.size()) {
      Append(events_, event);
    } else {
      auto& prior = events_[event_cursor_];
      prior.incoming.reset();
      prior.outgoing.reset();
      if (prior != event) prior = event;
    }
    ++event_cursor_;
  }
  // All physical reads and their index entries are emitted together, in
  // increasing point order. Source entries are controls and never reads.
  Point New(FlowEvent event={}) {
    RequireTree(!event.read, Error::kOwnership);
    return Emit(event);
  }
  Point NewRead(FlowEvent event, FlowReferenceSite site, std::optional<FlowExceptionContext> exceptions,
                std::optional<StmtId> owner) {
    RequireTree(event.read && event.read->value < tree_.symbols.size(), Error::kOwnership);
    const auto point = Emit(event);
    Reference(point, *event.read, FlowReferenceKind::kRead, site, exceptions, owner);
    return point;
  }
  Point Emit(FlowEvent& event) {
    RequireTree(event_cursor_<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    event.provenance=FlowProvenance::kPreserved;
    event.owner=current_owner_;event.entry_evaluation=current_entry_evaluation_;Point result{static_cast<std::uint32_t>(event_cursor_)};PlaceEvent(event);Append(activation_.events,{current_scope_,current_scope_});
    if(native_scopes_)Append(activation_.loop_events,{current_loop_,current_loop_});return result;
  }
  void InitializeSourceEntries() {
    RequireTree(event_cursor_ == 0 && activation_.events.empty() && activation_.loop_events.empty(), Error::kOwnership);
    terminal_ = {0};
    dispatch_ = {1};
    const auto first = static_cast<std::size_t>(dispatch_.value) + 1;
    const auto statements = tree_.statements.size();
    const auto expressions = tree_.expressions.size();
    constexpr auto point_limit = std::numeric_limits<std::uint32_t>::max();
    RequireTree(statements <= point_limit - first &&
        expressions <= point_limit - first - statements, Error::kResourceLimit);
    const auto size = first + statements + expressions;
    // Expressions commonly add an evaluation and a link beyond their entry.
    // An omitted statement can hide a whole subtree, so only plan for the
    // mandatory entries in that case. Keep any reusable edge buffer.
    const bool no_omissions = std::none_of(projection_.omitted.begin(), projection_.omitted.end(),
        [](std::uint8_t omitted) { return omitted != 0; });
    const auto estimate = no_omissions && expressions <= point_limit - size ? size + expressions : size;
    const auto initial = [&](std::size_t limit) {
      const auto rounded_limit = std::bit_floor(limit);
      if (estimate <= rounded_limit) return std::bit_ceil(estimate);
      return size <= rounded_limit ? std::bit_ceil(size) : size;
    };
    if (edges_.capacity() == 0 && size <= edges_.max_size()) {
      // Even a projection with omissions emits the dispatch and entry
      // spine. Avoid replaying every geometric growth step from one edge.
      edges_.reserve(no_omissions ? initial(edges_.max_size()) : statements + first);
    }
    if (result_.statement_order.capacity() < statements)
      result_.statement_order.reserve(statements);
    const auto sized = [&](auto& rows, auto entry) {
      RequireTree(size <= rows.max_size(), Error::kResourceLimit);
      if (rows.capacity() < size) rows.reserve(initial(rows.max_size()));
      rows.resize(size, entry);
    };
    FlowEvent entry;
    entry.provenance = FlowProvenance::kPreserved;
    if (events_.empty()) {
      sized(events_, entry);
      event_cursor_ = size;
    } else {
      if (events_.capacity() < size) events_.reserve(initial(events_.max_size()));
      while (event_cursor_ < size) {
        // The owner is installed by the current statement/expression
        // walk. Omitted entries must not inherit a prior owner.
        if (event_cursor_ < events_.size()) events_[event_cursor_].owner.reset();
        PlaceEvent(entry);
      }
    }
    sized(activation_.events, FlowScopeEvent{current_scope_, current_scope_});
    if (native_scopes_) sized(activation_.loop_events, FlowLoopScopeEvent{current_loop_, current_loop_});
    // Cleanup can lose nested-unit facts while the invocation's body
    // activation stays live. Its loop unit is intentionally unmodeled.
    const auto enclosing = EnclosingScope{tree_.body_scope};
    activation_.events[dispatch_.value] = {enclosing, enclosing};
    if (native_scopes_) activation_.loop_events[dispatch_.value] = {};
    Resize(result_.statements, statements);
    Resize(result_.expressions, expressions);
    auto point = static_cast<std::uint32_t>(first);
    for (std::size_t i = 0; i < statements; ++i) {
      result_.statements[i] = repeats_[i] = Point{point++};
    }
    for (auto& expression : result_.expressions) {
      expression = Point{point++};
    }
  }
  Point Define(SymbolId binding,FlowDefinitionKind kind,std::optional<SymbolId> copy={},
      std::optional<ExprId> value={},std::optional<StmtId> declaration={},
      std::optional<ExprId> write={},FlowWriteEffect effect=FlowWriteEffect::kObservable,
      std::optional<DiscardedId> discarded={},std::optional<FlowExceptionContext> exceptions={},
      std::optional<StmtId> owner={}) {
    RequireTree(definitions_.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    FlowEvent event{FlowEventKind::kDefinition,{},FlowDefinitionId{static_cast<std::uint32_t>(definitions_.size())}};
    event.effects=SourceEffects{analysis::LanguageEffect::kLexicalWrite};
    event.discarded=discarded;
    const auto point=New(event);
    if (definitions_.capacity() == 0) definitions_.reserve(tree_.symbols.size());
    Append(definitions_,{point,Resolve(binding),kind,copy,value,declaration,write,effect});
    if(result_.original) {
      const OriginalSourceDefinition* original=nullptr;
      // Assignment-backed declaration projections retain their original
      // write occurrence. Native declarations use their own checked commit,
      // never the initializer's expression identity as a surrogate write.
      if(write&&!result_.original->definitions.empty()) {
        original=result_.original->definitions.Find(*write);
      } else if(declaration) {
        original=result_.original->declarations.Find(*declaration);
      }
      if (original && original->binding == binding) {
        const auto* result = std::get_if<OriginalResultDefinition>(&original->origin);
        if (value == (result ? result->operand : original->input))
          definitions_.back().original = original;
      }
    }
    if(write || kind==FlowDefinitionKind::kUndefinedStore ||
        kind==FlowDefinitionKind::kInitializer || kind==FlowDefinitionKind::kAssignment)
      if(const auto site=definitions_.back().WriteSite())
        Reference(point,Resolve(binding),FlowReferenceKind::kWrite,*site,exceptions,owner);
    return point;
  }
  struct IterationProgram {Point start,allocation;};
  std::optional<IterationProgram> IterationCopies(StmtId loop, Point next,
                                                  std::span<const std::uint32_t> members) {
    if (members.empty()) return {};
    // ECMA-262 2025 14.7.4.3/.4: first and normal/continue unit replacement.
    // Capture old scalar values before changing CURRENT units. The spec builds
    // an unexposed environment earlier; these plain lexical reads/initializes
    // run no user code before publication. This models scalar epochs, not heap
    // allocation order or captured-cell equality. Never read from the new unit.
    const auto first_read = references_.size();
    const auto start=New();auto previous=start;
    for (const auto row : members) {
      const auto binding = native_->inputs[row].binding;
      const auto read = NewRead({FlowEventKind::kCopyInput, binding}, loop, {}, loop);
      Link(previous,read);previous=read;
    }
    FlowEvent event{FlowEventKind::kEnterIterationEnvironment};event.loop_environment=loop;
    const auto allocation=New(event);Link(previous,allocation);previous=allocation;
    // The reference table already contains this exact ordered read range.
    // Keep offsets only, so definition emission cannot invalidate a borrow.
    const auto past_read = references_.size();
    for (auto i = first_read; i < past_read; ++i) {
      const FlowCapturedValue input{references_[i].point, references_[i].binding};
      const auto commit=Define(input.binding,FlowDefinitionKind::kIterationCopy,{},{},{},{},FlowWriteEffect::kInert);
      definitions_.back().input=input;Link(previous,commit);previous=commit;
    }
    Link(previous,next);return IterationProgram{start,allocation};
  }
  void Reference(FlowPoint point,SymbolId binding,FlowReferenceKind kind,FlowReferenceSite site,std::optional<FlowExceptionContext> exceptions={},std::optional<StmtId> owner={}) {
    // No storage for a method without references. Use the binding count
    // as a first estimate, then grow only for repeated occurrences.
    if (references_.capacity() == 0)
      references_.reserve(std::min(tree_.symbols.size(), tree_.expressions.size()));
    Append(references_,{point,binding,kind,site,exceptions,owner});
  }
  void Link(Point from,Point to,FlowCompletion completion=FlowCompletion::kNormal) {
    const FlowLink next = edge_cursor_;
    auto& incoming = events_[to.value].incoming;
    auto& outgoing = events_[from.value].outgoing;
    if (edge_cursor_ == edges_.size()) {
      Append(edges_, {from, to, completion, incoming, outgoing});
    } else {
      // Compare against the last physical row, never against a hash or
      // an event count. Rebuild retired edges and splice changed chains
      // into the current candidate without touching unrelated rows.
      auto& prior = edges_[edge_cursor_];
      if (prior.from != from || prior.to != to || prior.completion != completion ||
          !prior.active || !prior.present || prior.incoming != incoming || prior.outgoing != outgoing)
        prior = FlowEdge{from, to, completion, incoming, outgoing};
    }
    if (replay_) replay_->Link(from, to, completion, next, outgoing);
    ++edge_cursor_;
    incoming = outgoing = next;
  }
  // Before completion analysis, a result save inside a try can appear
  // to throw into its own handler. Earlier direct body declarations
  // have committed on every path reaching a subsequent statement. Prove
  // only the PutValue port here. The RHS keeps all its exception edges.
  bool InitializedBodyStore(const TreeExpression& node, const Context& context) {
    if (!context.body_position || !projection_.original ||
        projection_.original->exception_stages.empty()) return false;
    const auto* assignment = std::get_if<AssignmentExpr>(&node);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    if (!target || Resolve(target->symbol) != target->symbol) return false;
    if (body_initialized_.empty()) {
      body_initialized_.resize(tree_.symbols.size());
      const auto& body = std::get<BlockStmt>(tree_.statements[tree_.body.value].statement);
      for (std::size_t i = 0; i < body.child_count; ++i) {
        const auto id = tree_.children[body.first_child + i].value;
        const auto* decl = std::get_if<DeclarationStmt>(&tree_.statements[id].statement);
        const auto changed = [&](const auto& rows) { return !rows.empty() && bool(rows[id]); };
        if (changed(projection_.omitted)) continue;
        if (!decl || decl->initializer || changed(projection_.initializers) ||
            changed(projection_.declaration_completions) || changed(projection_.declaration_values) ||
            changed(projection_.forwarded_values) || changed(projection_.undefined_stores) ||
            changed(projection_.loop_declarations) || changed(projection_.statement_values)) continue;
        const auto symbol = decl->symbol;
        if (tree_.symbols[symbol.value].scope == tree_.body_scope && Resolve(symbol) == symbol &&
            WritableRecoveryBinding(tree_, symbol))
          body_initialized_[symbol.value] = i + 1;
      }
    }
    const auto declared = body_initialized_[target->symbol.value];
    return declared && declared < context.body_position;
  }
  // The returned graph never borrows the builder's traversal state.
  PhaseArena rows_;
  std::pmr::vector<std::uint32_t> body_initialized_{&rows_};
  SymbolId Resolve(SymbolId symbol) const {
    return BindingProjection{projection_.aliases,projection_.storage,projection_.read_bindings}.Storage(symbol);
  }
  FlowOptionalId<ExprId> ProjectedRead(ExprId entry) {
    if (projected_reads_.empty()) {
      projected_reads_.resize(tree_.expressions.size());
      projected_read_states_.resize(tree_.expressions.size());
    }
    auto id = entry;
    // Copy inference and snapshot validation share the final reader. Resolve
    // only requested chains and memoize every traversed replacement.
    while (projected_read_states_[id.value] == ReadState::kUnseen) {
      auto& state = projected_read_states_[id.value];
      if (projection_.transports.empty() || !projection_.transports[id.value]) {
        if (const auto replacement = projection_.replacements[id.value]) {
          state = ReadState::kPending;
          id = *replacement;
          continue;
        }
        const auto* read = std::get_if<SymbolExpr>(&tree_.expressions[id.value].expression);
        if (read && !projection_.ReadLiteral(id, read->symbol)) projected_reads_[id.value] = id;
      }
      state = ReadState::kDone;
    }
    RequireTree(projected_read_states_[id.value] == ReadState::kDone, Error::kOwnership);
    const auto read = projected_reads_[id.value];
    while (projected_read_states_[entry.value] == ReadState::kPending) {
      projected_reads_[entry.value] = read;
      projected_read_states_[entry.value] = ReadState::kDone;
      entry = *projection_.replacements[entry.value];
    }
    return read;
  }
  SymbolId ResolveRead(ExprId expression,SymbolId symbol) const {
    const auto target=BindingProjection{projection_.aliases,projection_.storage,projection_.read_bindings,projection_.read_sources}.Read(expression,symbol);
    RequireTree(target.value<tree_.symbols.size(),Error::kBinding);return target;
  }
  std::optional<SymbolId> CopyValue(ExprId id) {
    if(projection_.normal_bindings.empty()) {
      const auto read = ProjectedRead(id);
      return read ? std::optional{ResolveRead(*read, std::get<SymbolExpr>(tree_.expressions[read->value].expression).symbol)}
                  : std::nullopt;
    }
    const auto result=projection_.normal_bindings[id.value];
    if(result)RequireTree(result->value<tree_.symbols.size(),Error::kBinding);
    return result;
  }
  Point Expr(ExprId id, const Context& context) {
    tasks_.emplace_back(std::in_place_type<Expression>, id, context);
    return result_.expressions[id.value];
  }
  Point Property(ExprId site,ExprId base,MemberKey key,FlowReferenceKind kind,Point access,const Context& context,
      analysis::PropertyLookup lookup = analysis::PropertyLookup::kObject,
      std::optional<ExprId> after_reference = {}) {
    RequireTree(result_.properties.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    const FlowPropertyId id{static_cast<std::uint32_t>(result_.properties.size())};
    // Match the full physical phase, including its property identity and
    // effects. A partially initialized row cannot match a retired phase.
    FlowEvent acquired{FlowEventKind::kPropertyReference, {}, {}, site};
    acquired.SetProperty({id, FlowPropertyPhase::kAcquisition});
    acquired.effects = SourceEffects{};
    const auto acquisition = New(acquired);
    events_[access.value].SetProperty({id,FlowPropertyPhase::kAccess});
    const auto phase=[&](FlowPropertyPhase phase,SourceEffects effects) {
      const auto evaluation=effects.Evaluation();
      FlowEvent event{FlowEventKind::kPropertyReference, {}, {}, site};
      event.SetProperty({id, phase});
      event.discarded = context.discarded;
      event.effect = evaluation;
      event.effects = effects;
      const auto point = New(event);
      if(evaluation==ExpressionEvaluation::kRequired) {
        Link(point,context.thrown,FlowCompletion::kThrow);
        if(context.discarded)discarded_[context.discarded->value].effect=evaluation;
      }
      return point;
    };
    const auto resources=kSourceResourceFailures;
    // A super reference resolves the current function's retained home object
    // and its current prototype; it does not box/inspect the receiver as base.
    const auto receiver=phase(FlowPropertyPhase::kReceiver,lookup == analysis::PropertyLookup::kSuper ?
        CallbackEffects() : NormalPropertyReceiverEffects(base,result_.normal_kinds,resources));
    const auto conversion=phase(FlowPropertyPhase::kKey,NormalPropertyKeyEffects(key,result_.normal_kinds,resources));
    if(!result_.actions.empty())result_.actions[site.value]->before=receiver;
    Link(receiver,after_reference ? Expr(*after_reference,context.Operand(conversion)) : conversion);
    Link(conversion,access);
    FlowPropertyReference reference{acquisition,receiver,conversion,access,context.next,kind,site,base,key,context.Exceptions(),context.owner};
    reference.lookup = lookup;
    if(result_.original) {
      const auto range=result_.original->input_ranges[base.value];if(range.count)reference.original_base=range;
      if(const auto* computed=std::get_if<ComputedKey>(&key)) {
        const auto range=result_.original->input_ranges[computed->expression.value];if(range.count)reference.original_key=range;
      }
    }
    Append(result_.properties,std::move(reference));return acquisition;
  }
  Point Stmt(StmtId id, const Context& context) {
    if (!iteration_scopes_.empty()) {
      RequireTree(id.value < iteration_scopes_.size() && !iteration_scopes_[id.value], Error::kOwnership);
      iteration_scopes_[id.value] = IterationEnclosure{context.iteration};
    }
    tasks_.emplace_back(std::in_place_type<Statement>, id, context);
    return result_.statements[id.value];
  }
  Point Sequence(StmtId block_id,std::uint32_t first,std::uint32_t end,const Context& context,StmtId parent) {
    const auto& block=std::get<BlockStmt>(tree_.statements[block_id.value].statement);
    RequireTree(first<=end && end<=block.child_count,Error::kOwnership);
    auto next=context.next;
    for (auto i = end; i > first; --i) {
      auto child = context.Child(next, parent);
      if (block_id == tree_.body) child.body_position = i;
      next = Stmt(tree_.children[block.first_child + i - 1], child);
    }
    return next;
  }
  Point AfterImplicitClose(StmtId loop, Point handler) const {
    RequireTree(loop.value<result_.iterations.size() && result_.iterations[loop.value],Error::kOwnership);
    const auto& ports=*result_.iterations[loop.value];
    RequireTree(ports.throw_close<result_.iteration_closes.size(),Error::kOwnership);
    return handler==result_.iteration_closes[ports.throw_close].entry ? ports.thrown : handler;
  }
  Point CloseFailureTarget(StmtId loop,Point handler) const {
    const auto& ports=*result_.iterations[loop.value];
    const auto& syntax=std::get<ForOfStmt>(tree_.statements[loop.value].statement);
    if(syntax.lowering==ForOfLowering::kLanguage)return ports.thrown;
    // An inline close marks the iterator closed even if its getter throws.
    // Its own implicit catch would only carry the same failure out.
    return AfterImplicitClose(loop,handler);
  }
  FlowIteratorAwait IteratorAwait(Point resumed, Point rejected) {
    const auto before = New({FlowEventKind::kSuspend});
    events_[before.value].effect = ExpressionEvaluation::kRequired;
    events_[before.value].effects = CallbackEffects(analysis::LanguageEffect::kSuspension);
    Link(before, resumed, FlowCompletion::kResumeNext);
    Link(before, rejected, FlowCompletion::kResumeThrow);
    return {before, resumed, rejected};
  }
  std::uint32_t Close(StmtId loop,analysis::PendingCompletionKind pending,Point target,Point thrown,FlowCompletion completion) {
    const auto entry=New(),read=New({FlowEventKind::kEvaluation}),missing=New(),call=New({FlowEventKind::kEvaluation}),check=New(),success=New(),getter_error=New(),call_error=New(),primitive=New();
    for(const auto action:{read,call}){events_[action.value].effects=CallbackEffects();events_[action.value].effect=ExpressionEvaluation::kRequired;}
    const auto& syntax=std::get<ForOfStmt>(tree_.statements[loop.value].statement);
    std::optional<Point> bypass;
    if(syntax.lowering==ForOfLowering::kArkInlineClose) {
      bypass=New();
      Link(entry,*bypass,FlowCompletion::kTaken);
      Link(entry,read,FlowCompletion::kNotTaken);
      Link(*bypass,target,completion);
    } else Link(entry,read);
    Link(read,missing);Link(read,getter_error,FlowCompletion::kThrow);
    Link(missing,success,FlowCompletion::kTaken);Link(missing,call,FlowCompletion::kNotTaken);
    const bool original_throw=pending==analysis::PendingCompletionKind::kThrow;
    std::optional<FlowCloseAwait> await;
    if (syntax.mode == analysis::IteratorMode::kAsync) {
      const auto rejected = New();
      const auto port = IteratorAwait(check, rejected);
      const auto destination = original_throw ? target : thrown;
      Link(rejected, destination, FlowCompletion::kThrow);
      await = FlowCloseAwait{port, {analysis::CloseOutcomeKind::kAwaitReject,
          analysis::PendingCompletionKind::kThrow,
          original_throw ? FlowClosePayload{FlowPendingPayload{entry}} :
              FlowClosePayload{FlowCloseErrorPayload{port.before}}, destination}};
    }
    Link(call,await ? await->port.before : check);Link(call,call_error,FlowCompletion::kThrow);
    Link(check,success,FlowCompletion::kTaken);Link(check,primitive,FlowCompletion::kNotTaken);
    Link(success,target,completion);
    for(const auto failure:{getter_error,call_error,primitive})Link(failure,original_throw?target:thrown,FlowCompletion::kThrow);
    const auto id=static_cast<std::uint32_t>(result_.iteration_closes.size());
    FlowIterationClose close{loop,pending,entry,read,missing,call,check,success,getter_error,call_error,primitive,target,thrown,completion};
    close.guard_bypass=bypass;
    close.await=await;
    for(std::size_t i=0;i<close.outcomes.size();++i){
      const auto outcome=static_cast<analysis::CloseOutcomeKind>(i+1);
      const bool preserved=original_throw||outcome==analysis::CloseOutcomeKind::kSuccessObject||outcome==analysis::CloseOutcomeKind::kMissingOrNullish;
      const auto error=outcome==analysis::CloseOutcomeKind::kGetterThrow?read:outcome==analysis::CloseOutcomeKind::kCallThrow?call:check;
      close.outcomes[i]={outcome,preserved?pending:analysis::PendingCompletionKind::kThrow,
          preserved?FlowClosePayload{FlowPendingPayload{entry}}:FlowClosePayload{FlowCloseErrorPayload{error}},preserved?target:thrown};
    }
    Append(result_.iteration_closes,std::move(close));return id;
  }
  void Abrupt(Point point,Point target,const Context& context,FlowCompletion completion,std::optional<analysis::PendingCompletionKind> transfer={},std::optional<StmtId> destination={},bool yield_close=false) {
    if(context.iteration && context.owner && completion!=FlowCompletion::kResumeReturn) {
      auto& statement=result_.statement_semantics[context.owner->value];
      RequireTree(statement && !statement->abrupt,Error::kOwnership);
      statement->abrupt=point;
    }
    if(context.iteration && result_.original && result_.original->iterations &&
        result_.original->iterations->view.completion_ports && (completion!=FlowCompletion::kResumeReturn || yield_close)) {
      RequireTree(!context.finalizer,Error::kUnsupportedSyntax);
      std::optional<StmtId> stop;
      if(completion==FlowCompletion::kJump) {
        RequireTree(destination && destination->value<iteration_scopes_.size() &&
            iteration_scopes_[destination->value],Error::kOwnership);
        stop=iteration_scopes_[destination->value]->loop;
        if(transfer==analysis::PendingCompletionKind::kContinue &&
            std::holds_alternative<ForOfStmt>(tree_.statements[destination->value].statement))stop=destination;
      }
      const auto pending=transfer.value_or(analysis::PendingCompletionKind::kReturn);
      const auto close_completion = yield_close ? FlowCompletion::kReturn : completion;
      std::pmr::vector<NativeCloseRouteKey> path{&rows_};
      auto handler=context.thrown;
      auto loop=context.iteration;auto continuation=target;
      while(loop && loop!=stop) {
        RequireTree(loop->value<iteration_scopes_.size() &&
            iteration_scopes_[loop->value] && path.size()<iteration_scopes_.size(),Error::kOwnership);
        // On the preserving edge this iterator has already closed. Remove
        // only its implicit throw action, keeping any intervening user catch.
        // The remaining handler also distinguishes cached outer suffixes.
        handler=AfterImplicitClose(*loop,handler);
        const NativeCloseRouteKey key{*loop,stop,pending,target,close_completion,handler};
        if(const auto found=close_routes_.find(key);found!=close_routes_.end()) {
          continuation=found->second;break;
        }
        path.push_back(key);loop=iteration_scopes_[loop->value]->loop;
      }
      for(auto i=path.size();i!=0;--i) {
        const auto& key=path[i-1];
        const auto id=key.loop;
        const auto thrown=CloseFailureTarget(id,key.thrown);
        const auto c=Close(id,pending,continuation,thrown,close_completion);
        continuation=result_.iteration_closes[c].entry;
        close_routes_.emplace(key,continuation);
      }
      Link(point,continuation,completion);return;
    }
    if(context.iteration && (completion!=FlowCompletion::kResumeReturn || yield_close)) {
      const auto loop=*context.iteration;
      bool leaves = true;
      if (completion == FlowCompletion::kJump) {
        RequireTree(destination && destination->value < iteration_scopes_.size() &&
            iteration_scopes_[destination->value], Error::kOwnership);
        // Break/continue inside a nested ordinary loop or labelled block
        // does not leave this iterator's body. The target's native enclosing
        // iterator is indexed when its statement is scheduled, not inferred
        // from a flow-point number or a bytecode jump layout.
        leaves = iteration_scopes_[destination->value]->loop != loop;
        if (*destination == loop && transfer == analysis::PendingCompletionKind::kContinue)
          leaves = false;
      }
      if(leaves) {
        RequireTree(!context.finalizer,Error::kUnsupportedSyntax);
        RequireTree(loop.value<result_.iterations.size()&&result_.iterations[loop.value].has_value(),Error::kOwnership);
        // A local exception handler does not intercept a nonlocal transfer.
        // Without a port certificate this route may close only one iterator.
        const auto parent=result_.iterations[loop.value]->enclosing;
        RequireTree(!parent || (destination && iteration_scopes_[destination->value]->loop==parent),
            Error::kUnsupportedSyntax);
        const auto pending=transfer.value_or(analysis::PendingCompletionKind::kReturn);
        const auto close_completion = yield_close ? FlowCompletion::kReturn : completion;
        const auto close=Close(loop,pending,target,CloseFailureTarget(loop,context.thrown),close_completion);
        Link(point,result_.iteration_closes[close].entry,completion);return;
      }
    }
    Link(point,target,completion); // Bypass is a may-path, never evidence that cleanup is absent.
    // Break and continue within the same protected region do not run its
    // finally. The target's enclosing statement was visited before this jump.
    if (context.finalizer && (!destination || statement_finalizers_[destination->value] != context.finalizer)) {
      Link(point, *context.finalizer, FlowCompletion::kConservativeCleanup);
      Link(dispatch_, target, FlowCompletion::kConservativeCleanup);
    }
  }
  bool IsRetainedSelector(SymbolId symbol) const {
    return !retained_syntax_.empty() && tree_.symbols[symbol.value].temporary == TemporaryReason::kPendingCompletion;
  }
  bool IsRetainedSelectorWrite(const TreeStatement& syntax) const {
    if (const auto* declaration = std::get_if<DeclarationStmt>(&syntax))
      return IsRetainedSelector(declaration->symbol);
    const auto* expression = std::get_if<ExpressionStmt>(&syntax);
    if (!expression) return false;
    const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[expression->expression.value].expression);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    return target && IsRetainedSelector(target->symbol);
  }
  SourceEffects Intrinsic(ExprId id, ResourceFailureScope resources) const {
    return intrinsics_ ? intrinsics_->Resolve(tree_, id, result_.normal_kinds, resources)
                       : NormalValueEffects(tree_.expressions[id.value].expression, result_.normal_kinds, resources);
  }
  void Build(const Expression& at) {
    RequireTree(!seen_[at.id.value],Error::kOwnership);seen_[at.id.value]=1;
    const auto start=result_.expressions[at.id.value];const auto& context=at.context;
    current_owner_=context.owner;current_entry_evaluation_=context.entry_evaluation;
    current_scope_=context.owner?statement_scopes_[context.owner->value]:FlowScopeContext{UnmodeledScope{}};
    current_loop_=context.loop_scope;
    activation_.events[start.value]={current_scope_,current_scope_};
    if(native_scopes_)activation_.loop_events[start.value]={current_loop_,current_loop_};
    events_[start.value].owner=context.owner;events_[start.value].entry_evaluation=context.entry_evaluation;
    // Publish edits where their current execution boundary is built. Value
    // solvers must not rediscover projection facets from a mutable plan.
    const auto& source=tree_.expressions[at.id.value].expression;
    const auto present=[&](const auto& values){return !values.empty()&&bool(values[at.id.value]);};
    if (!retained_syntax_.empty()) {
      if (const auto* read = std::get_if<SymbolExpr>(&source); read && IsRetainedSelector(read->symbol))
        RequireTree(Resolve(read->symbol) == read->symbol && !present(projection_.replacements) &&
            !present(projection_.transports) && !present(projection_.read_literals) &&
            !present(projection_.read_sources), Error::kOwnership);
    }
    if(present(projection_.replacements)||present(projection_.transports)||present(projection_.read_sources)||
        present(projection_.read_literals)||IntrinsicLexicalDependency(source)!=LexicalDependency::kReferences||
        std::holds_alternative<GlobalNameExpr>(source))events_[start.value].provenance=FlowProvenance::kChanged;
    if(const auto* read=std::get_if<SymbolExpr>(&source)) {
      const auto edited=[&](const auto& values){return !values.empty()&&bool(values[read->symbol.value]);};
      if(edited(projection_.aliases)||edited(projection_.storage)||edited(projection_.read_bindings)||edited(projection_.literals))
        events_[start.value].provenance=FlowProvenance::kChanged;
    }
    if(!result_.normal_exits.empty())result_.normal_exits[at.id.value]=context.next;
    result_.value_uses[at.id.value]=context.value_use;
    if(context.expression_role==ExpressionRole::kArgumentCarrier && !std::holds_alternative<ArrayExpr>(source)) {
      // ArrayArguments already owns the private-array/no-iteration proof.
      // Match the printer's positional-argument semantics; no expression-level
      // replacement can turn this syntax-only carrier into an evaluated value.
      PropertyRange properties{};
      if(const auto* array=std::get_if<ObjectExpr>(&source)) {
        RequireTree(array->kind==AggregateKind::kArray,Error::kOwnership);properties=array->properties;
      } else RequireTree(std::holds_alternative<EmptyArrayExpr>(source),Error::kOwnership);
      result_.value_uses[at.id.value]=FlowValueUse::kUnmodeled;
      if(!result_.normal_exits.empty())result_.normal_exits[at.id.value].reset();
      auto next=context.next;
      for(std::uint32_t i=properties.count;i>0;--i) {
        next=Expr(tree_.properties[properties.first+i-1].value,context.Operand(next));
      }
      Append(result_.argument_carriers,FlowArgumentCarrier{at.id,start,context.next,properties});
      Link(start,next);return;
    }
    if(!result_.expression_transports.empty())result_.expression_transports[at.id.value]=context.transport;
    if(!projection_.transports.empty()&&projection_.transports[at.id.value]) {
      Link(start,context.next);return;
    }
    if(auto replacement=projection_.replacements[at.id.value]) {
      // Preserve the final read occurrence for snapshot validation. An
      // original expression ID retains its entry, but has no action here.
      if (projection_.original) ProjectedRead(at.id);
      events_[result_.expressions[replacement->value].value].provenance=FlowProvenance::kChanged;
      auto destination=context;
      if(!destination.transport&&!projection_.transported_reads.empty())
        destination.transport=projection_.transported_reads[at.id.value];
      Link(start,Expr(*replacement,destination));return;
    }
    const auto& node=tree_.expressions[at.id.value].expression;
    const auto carry = Carry(at.id);
    using CarryKind = CarriedRecoveryKind;
    const bool carried_write = carry == CarryKind::kStore || carry == CarryKind::kRestore ||
        carry == CarryKind::kSeed;
    if(const auto* choice=std::get_if<ConditionalExpr>(&node)) {
      const auto branch=New({FlowEventKind::kTruthBranch,{},{},choice->condition});Link(start,Expr(choice->condition,context.Operand(branch)));
      Link(branch,Expr(choice->consequent,context),FlowCompletion::kTaken);Link(branch,Expr(choice->alternate,context),FlowCompletion::kNotTaken);
      if (carry == CarryKind::kGuard) {
        // The original failure completes only from the explicit TDZ arm;
        // neither lexical sampling nor the own data read can throw.
        CarriedEffect(branch, {analysis::LanguageEffect::kGuard});
        result_.actions[at.id.value] = FlowAction{branch, context.next, context.Exceptions()};
      }
      return;
    }
    if(const auto* logical=std::get_if<LogicalExpr>(&node)) {
      const auto branch=New({logical->operation==TreeLogical::kNullish?FlowEventKind::kNullishBranch:FlowEventKind::kTruthBranch,{},{},logical->left});
      Link(start,Expr(logical->left,context.Operand(branch)));
      const auto right=logical->operation==TreeLogical::kOr?FlowCompletion::kNotTaken:FlowCompletion::kTaken;
      const auto keep = right == FlowCompletion::kTaken ? FlowCompletion::kNotTaken : FlowCompletion::kTaken;
      auto destination = context.next;
      const auto& test = events_[destination.value];
      // Short-circuiting returns the tested operand unchanged. An immediate
      // test of that same result cannot choose the opposite arm.
      if (!test.carried_intrinsic && test.expression == at.id && test.kind == events_[branch.value].kind) {
        for (auto edge = test.outgoing; edge; edge = edges_[*edge].outgoing) {
          if (edges_[*edge].completion == keep) destination = edges_[*edge].to;
        }
      }
      Link(branch, destination, keep);
      Link(branch,Expr(logical->right,context),right);return;
    }
    if(const auto* array=std::get_if<ArrayExpr>(&node)) {
      auto next=context.next;
      for(std::uint32_t i=array->elements.count;i>0;--i) {
        auto element = context.Operand(next);
        // Buffered entries are initialized by the allocation. A later own
        // definition in a signature has its own original resource exit.
        element.parameter_initializer &= i > array->buffered;
        next=Expr(tree_.arguments[array->elements.first+i-1],element);
      }
      // A parameter expression's buffered initializer corresponds to a
      // conservative caller exit of the original allocation instruction.
      const auto resource_scope = context.parameter_initializer
          ? ResourceFailureScope::kObservable : kSourceResourceFailures;
      const auto effects=Intrinsic(at.id, resource_scope);
      FlowEvent array_event{FlowEventKind::kEvaluation, {}, {}, at.id};
      array_event.effects = effects;
      array_event.effect = effects.Evaluation();
      const auto allocation = New(array_event);
      Link(allocation,next);
      if(effects.exceptional==analysis::ExceptionalCompletion::kMayThrow)Link(allocation,context.thrown,FlowCompletion::kThrow);
      if(!result_.actions.empty())result_.actions[at.id.value]=FlowAction{allocation,next,context.Exceptions()};
      Link(start,allocation);return;
    }
    if (std::get_if<PatternFailureExpr>(&node) || std::get_if<NamedTdzExpr>(&node)) {
      const auto failed=New({FlowEventKind::kEvaluation,{},{},at.id});
      events_[failed.value].effects=Intrinsic(at.id, kSourceResourceFailures);
      if (carry == CarryKind::kTdz) CarriedEffect(failed, CarriedRecoveryEffects(carry));
      events_[failed.value].effect=ExpressionEvaluation::kRequired;Link(failed,context.thrown,FlowCompletion::kThrow);
      if(!result_.actions.empty())result_.actions[at.id.value]=FlowAction{failed,context.next, context.Exceptions()};
      Link(start,failed);return;
    }
    if(const auto* aggregate=std::get_if<ObjectExpr>(&node)) {
      const auto resource_scope = context.parameter_initializer
          ? ResourceFailureScope::kObservable : kSourceResourceFailures;
      const auto effects=Intrinsic(at.id, resource_scope);
      const bool private_wrapper = carry == CarryKind::kWrapper;
      const bool required = !private_wrapper && (context.parameter_initializer ||
          projection_.evaluations[at.id.value] != ExpressionEvaluation::kInert);
      const auto action=[&](FlowEventKind kind,Point next) {
        const auto point=New({kind,{},{},at.id});
        events_[point.value].effects=required?effects:SourceEffects{};
        events_[point.value].effect=events_[point.value].effects->Evaluation();
        if (private_wrapper) CarriedEffect(point, CarriedRecoveryEffects(carry));
        events_[point.value].discarded=context.discarded;
        Link(point,next);
        if(required) {
          Link(point,context.thrown,FlowCompletion::kThrow);
          if(context.discarded)discarded_[context.discarded->value].effect=ExpressionEvaluation::kRequired;
        }
        return point;
      };
      auto next=context.next;
      // ECMA-262 Object/Array Initializer evaluation: allocate, then evaluate
      // each value and CreateDataProperty on normal completion. Children own
      // their callbacks; the aggregate has only allocation/resource effects.
      for(std::uint32_t i=aggregate->properties.count;i>0;--i) {
        const auto property=aggregate->properties.first+i-1;
        RequireTree(property<tree_.properties.size()&&!result_.property_initializers[property],Error::kOwnership);
        const auto& member = tree_.properties[property];
        const bool spread=!member.key && !member.computed_key;
        const bool prototype = member.effect == ObjectPropertyEffect::kSetPrototype;
        const auto define=action(prototype ? FlowEventKind::kObjectPrototype : spread ? FlowEventKind::kObjectSpread : FlowEventKind::kAggregateDefinition,next);
        // The pinned Ark definition converts the already evaluated key at
        // this action, after the value. Coercion may call user code or throw.
        if (spread || CoercesKeyAfterValue(member.key_coercion)) {
          events_[define.value].effects=CallbackEffects();events_[define.value].effect=ExpressionEvaluation::kRequired;
          if(!required)Link(define,context.thrown,FlowCompletion::kThrow);
        }
        result_.property_initializers[property]=FlowAction{define,next,context.Exceptions()};
        next=Expr(member.value,context.Operand(define));
        if (member.computed_key) {
          if (member.kind != ObjectPropertyKind::kData) {
            // The native key conversion may throw before method creation.
            // Keep this callback separate from the private own definition.
            const auto conversion = New({FlowEventKind::kEvaluation});
            auto& event = events_[conversion.value];
            event.effects = CallbackEffects();
            event.effect = ExpressionEvaluation::kRequired;
            event.discarded = context.discarded;
            Link(conversion, next);
            Link(conversion, context.thrown, FlowCompletion::kThrow);
            if (context.discarded) discarded_[context.discarded->value].effect = ExpressionEvaluation::kRequired;
            next = conversion;
          }
          next=Expr(*member.computed_key,context.Operand(next));
        }
      }
      const auto allocation=action(FlowEventKind::kEvaluation,next);
      Append(result_.aggregates,FlowAggregate{at.id,allocation,next,context.next,aggregate->properties,context.Exceptions()});
      if(!result_.actions.empty())result_.actions[at.id.value]=FlowAction{allocation,next,context.Exceptions()};
      Link(start,allocation);return;
    }
    if (const auto* klass = std::get_if<ClassExpr>(&node);
        klass && klass->definition && klass->definition->class_self) {
      const auto& initialization = *klass->definition->class_self;
      RequireTree(initialization.certificate && result_.original,
                  Error::kOwnership);
      const auto creation = klass->definition->operation;
      RequireTree(creation.value < result_.original->operations.size(),
                  Error::kOwnership);
      std::optional<analysis::OpId> call;
      for (const auto& port : initialization.ports) {
        if (port.kind == ClassSelfPortKind::kInitializerBefore)
          call = port.operation;
      }
      RequireTree(call && call->value < result_.original->operations.size(),
                  Error::kOwnership);
      const auto allocation = New({FlowEventKind::kEvaluation, {}, {}, at.id});
      const auto inner = New(), before = New({FlowEventKind::kEvaluation}),
                 commit = New();
      const auto apply = [&](Point point, const OriginalOperation& op) {
        const SourceEffects effects{op.normal, op.before_throw, op.exceptional};
        events_[point.value].effects = effects;
        events_[point.value].effect = effects.Evaluation();
        if (op.exceptional == analysis::ExceptionalCompletion::kMayThrow)
          Link(point, context.thrown, FlowCompletion::kThrow);
      };
      apply(allocation, result_.original->operations[creation.value]);
      apply(before, result_.original->operations[call->value]);
      Link(allocation, inner);
      Link(inner, before);
      Link(before, commit);
      Link(commit, context.next);
      for (const auto capture : projection_.cells->Captured(at.id)) {
        Append(result_.unit_captures,
               FlowUnitCapture{allocation, Resolve(capture.binding)});
      }
      if (!result_.actions.empty())
        result_.actions[at.id.value] =
            FlowAction{allocation, inner, context.Exceptions()};
      Append(result_.class_initializations,
             FlowClassInitialization{at.id,
                                     allocation,
                                     inner,
                                     before,
                                     commit,
                                     context.Exceptions()});
      Link(start, klass->heritage
                      ? Expr(*klass->heritage, context.Operand(allocation))
                      : allocation);
      return;
    }
    if (tree_.derived_protocol)
      if (const auto* super = std::get_if<SuperCallExpr>(&node)) {
        // ECMA SuperCall constructs first, then BindThisValue checks and
        // commits. These are distinct physical phases, even though syntax is
        // one call.
        const auto construct = New({FlowEventKind::kEvaluation, {}, {}, at.id});
        const auto bind = New({FlowEventKind::kEvaluation, {}, {}, at.id});
        const SourceEffects guard{analysis::LanguageEffect::kGuard,
                                  analysis::LanguageEffect::kGuard,
                                  analysis::ExceptionalCompletion::kMayThrow};
        events_[construct.value].discarded = context.discarded;
        events_[bind.value].discarded = context.discarded;
        events_[construct.value].effects = CallbackEffects();
        events_[construct.value].effect = ExpressionEvaluation::kRequired;
        events_[bind.value].effects = guard;
        events_[bind.value].effect = ExpressionEvaluation::kRequired;
        Link(construct, bind);
        Link(construct, context.thrown, FlowCompletion::kThrow);
        Link(bind, context.next);
        Link(bind, context.thrown, FlowCompletion::kThrow);
        if (context.discarded)
          discarded_[context.discarded->value].effect =
              ExpressionEvaluation::kRequired;
        if (!result_.actions.empty())
          result_.actions[at.id.value] = FlowAction{
              construct, context.next, context.Exceptions()};
        Append(result_.derived_constructions,
               FlowDerivedConstruction{
                   at.id,
                   {construct, bind, context.Exceptions()},
                   {bind, context.next, context.Exceptions()}});
        auto next = construct;
        if (const auto* arguments = std::get_if<ArgumentRange>(&super->arguments)) {
          for (std::uint32_t i = arguments->count; i > 0; --i) {
            next = Expr(tree_.arguments[arguments->first + i - 1], context.Operand(next));
          }
        } else {
          const auto* spread = std::get_if<SpreadArguments>(&super->arguments);
          RequireTree(spread, Error::kOwnership);
          next = Expr(spread->iterable, context.Operand(next));
        }
        Link(start, next);
        return;
      }
    // Compare the final physical event, not a placeholder that is missing
    // its read, effects and discard site. The proof fields start empty even
    // if the detached row came from a successfully refined projection.
    FlowEvent event{FlowEventKind::kEvaluation, {}, {}, at.id};
    event.discarded = context.discarded;
    const auto resource_scope = context.parameter_initializer && std::get_if<ArrayElement>(&node)
        ? ResourceFailureScope::kObservable : kSourceResourceFailures;
    const auto intrinsic = Intrinsic(at.id, resource_scope);
    const auto evaluation = intrinsic.Evaluation();
    bool required = evaluation == ExpressionEvaluation::kRequired &&
        projection_.evaluations[at.id.value] != ExpressionEvaluation::kInert;
    if (const auto* read = std::get_if<SymbolExpr>(&node); read && !projection_.ReadLiteral(at.id, read->symbol)) {
      event.read = ResolveRead(at.id, read->symbol);
      event.kind = FlowEventKind::kRead;
    }
    const bool yields = std::get_if<YieldExpr>(&node) != nullptr;
    const bool suspension = yields || std::get_if<AwaitExpr>(&node);
    if (suspension) event.kind = FlowEventKind::kSuspend;
    const auto* update = std::get_if<UpdateExpr>(&node);
    if (update) {
      RequireTree(result_.captured_inputs.size() < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      event.input = FlowInputId{static_cast<std::uint32_t>(result_.captured_inputs.size())};
    }
    const auto* assignment = std::get_if<AssignmentExpr>(&node);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    std::optional<StmtId> declaration;
    if (target) {
      if (!initializers_.empty()) declaration = initializers_[at.id.value];
      // A checked generation write realizes the lexical unit even if its
      // result is unused. Other writes to the same binding stay eligible.
      const bool private_binding = !projection_.private_bindings.empty() &&
          projection_.private_bindings[Resolve(target->symbol).value];
      required = !private_binding || carried_write || (!declaration && !projection_.normal_stores[at.id.value]);
    }
    event.effect = required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
    event.effects = required ? intrinsic : SourceEffects{};
    if (carry != CarryKind::kOrdinary) {
      event.carried_intrinsic = true;
      event.effects = carried_write ? SourceEffects{} : CarriedRecoveryEffects(carry);
      event.effect = event.effects->Evaluation();
    }
    const auto effect = event.read ? NewRead(event, at.id, context.Exceptions(), context.owner) : New(event);
    auto normal = context.next;
    if(!projection_.cells->captures.empty())for(const auto capture:projection_.cells->Captured(at.id)) {
      Append(result_.unit_captures,FlowUnitCapture{effect,Resolve(capture.binding)});
    }
    if(!result_.actions.empty())result_.actions[at.id.value]=FlowAction{effect,context.next,context.Exceptions()};
    if (const auto* name = std::get_if<GlobalNameExpr>(&node))
      Append(names_, {effect, name->name, at.id, context.owner});
    if (target) {
      const auto copied = CopyValue(assignment->value);
      const auto kind = declaration ? FlowDefinitionKind::kInitializer : FlowDefinitionKind::kAssignment;
      if (declaration && context.discarded) {
        discarded_[context.discarded->value].initializer = Resolve(target->symbol);
        discarded_[context.discarded->value].evaluation = assignment->value;
      }
      normal = Define(target->symbol, kind, copied, assignment->value, declaration, at.id,
          required ? FlowWriteEffect::kObservable : FlowWriteEffect::kInert,
          context.discarded, context.Exceptions(), context.owner);
      Link(normal, context.next);
      WriteAction(definitions_.back(), FlowAction{effect, context.next, context.Exceptions()});
    }
    std::optional<FlowPoint> numeric_calculation;
    if (update) {
      normal=Define(update->symbol,FlowDefinitionKind::kUpdate,{},at.id,{},at.id,FlowWriteEffect::kObservable,context.discarded,context.Exceptions(),context.owner);Link(normal,context.next);
      // Source resource failures are excluded. Once ToNumeric succeeds, adding
      // or subtracting one has no callback or language exception. Keep its
      // boundary separate from the success-only binding definition nonetheless.
      FlowEvent calculation;
      calculation.effects = SourceEffects{};
      numeric_calculation = New(calculation);
      Link(*numeric_calculation,normal);
    }
    if (carried_write) {
      RequireTree(events_[normal.value].definition.has_value(), Error::kOwnership);
      CarriedEffect(normal, CarriedRecoveryEffects(carry));
    }
    if (context.discarded && (required || (carry != CarryKind::kOrdinary &&
        (event.effect == ExpressionEvaluation::kRequired || events_[normal.value].effect == ExpressionEvaluation::kRequired))))
      discarded_[context.discarded->value].effect = ExpressionEvaluation::kRequired;
    if (context.entry_evaluation && at.id.value < parameter_guards_.size() &&
        parameter_guards_[at.id.value]) {
      const auto guard = New();
      Link(effect, guard);
      Link(guard, numeric_calculation.value_or(normal));
      Link(guard, context.thrown, FlowCompletion::kThrow);
      Append(result_.parameter_guards,
             FlowParameterGuard{at.id, *parameter_guards_[at.id.value], guard,
                                normal});
    } else
      Link(effect, numeric_calculation.value_or(normal),
           suspension ? FlowCompletion::kResumeNext : FlowCompletion::kNormal);
    if(carry == CarryKind::kOrdinary &&
        evaluation==ExpressionEvaluation::kRequired &&
        projection_.evaluations[at.id.value]!=ExpressionEvaluation::kInert &&
        !projection_.normal_stores[at.id.value] && !InitializedBodyStore(node,context))Link(effect,context.thrown,suspension?FlowCompletion::kResumeThrow:FlowCompletion::kThrow);
    if (yields) {
      bool closes = false;
      if (result_.original && result_.original->iterations) {
        const auto& native = *result_.original->iterations;
        const auto at_route = std::ranges::lower_bound(native.yield_returns, at.id,
            [&](auto a, auto b) { return a < b; }, &OriginalYieldClose::expression);
        if (at_route != native.yield_returns.end() && at_route->expression == at.id) {
          RequireTree(context.iteration == native.statements[at_route->route.protocol.value] &&
              !context.finalizer, Error::kOwnership);
          closes = true;
        }
        const auto delegate = std::ranges::lower_bound(native.delegate_returns, at.id,
            [&](auto a, auto b) { return a < b; }, &OriginalDelegateClose::expression);
        if (delegate != native.delegate_returns.end() && delegate->expression == at.id) {
          const auto loop = native.statements[delegate->route.protocol.value];
          RequireTree(!closes && context.iteration == loop && !context.finalizer &&
              result_.iterations[loop.value] && !result_.iterations[loop.value]->enclosing,
              Error::kOwnership);
          closes = true;
        }
      }
      Abrupt(effect, terminal_, context, FlowCompletion::kResumeReturn, {}, {}, closes);
    }
    // References retain input values once. GetValue precedes call arguments;
    // PutValue follows RHS writes. Receiver/key failures cannot publish access.
    // All motion/liveness/trial consumers see these same phase edges.
    if(const auto* mutation=std::get_if<MemberMutationExpr>(&node)) {
      RequireTree(tree_.strictness==Strictness::kStrict,Error::kOwnership);
      const auto exceptions=context.Exceptions();
      const auto action=[&](SourceEffects effects) {
        const auto before=New({FlowEventKind::kEvaluation,{},{},at.id}),commit=New();
        events_[before.value].effects=effects;events_[before.value].effect=effects.Evaluation();
        events_[before.value].discarded=context.discarded;
        Link(before,commit);
        if(effects.exceptional==analysis::ExceptionalCompletion::kMayThrow)Link(before,context.thrown,FlowCompletion::kThrow);
        return FlowAction{before,commit,exceptions};
      };
      const auto get=action(CallbackEffects());
      const bool increment=std::holds_alternative<MemberIncrement>(mutation->operation);
      SourceEffects arithmetic=CallbackEffects();
      if(increment) {
        // After ToNumeric only a Number/BigInt remains. Adding/subtracting one
        // cannot invoke user code. The source target excludes resource failure;
        // independent resource-aware analyses still use ResourceFailureScope.
        arithmetic={};
      }
      const auto calculation=action(arithmetic);
      std::optional<FlowAction> conversion;
      if(increment)conversion=action(CallbackEffects());
      auto put=Property(at.id,mutation->target.base,mutation->target.key,FlowReferenceKind::kWrite,effect,context);
      Link(put,result_.properties.back().receiver);
      Link(calculation.normal,put);
      auto next=calculation.before;
      if(const auto* compound=std::get_if<MemberCompound>(&mutation->operation))next=Expr(compound->rhs,context.Operand(next));
      if(conversion){Link(conversion->normal,next);next=conversion->before;}
      Link(get.normal,next);
      auto get_context=context.Operand(get.normal);
      auto reference=Property(at.id,mutation->target.base,mutation->target.key,FlowReferenceKind::kRead,get.before,get_context);
      const auto receiver=result_.properties.back().receiver;
      Link(reference,receiver);
      auto first=reference;
      if(const auto* key=std::get_if<ComputedKey>(&mutation->target.key))first=Expr(key->expression,context.Operand(first));
      Link(start,Expr(mutation->target.base,context.Operand(first)));
      Append(result_.member_updates,FlowMemberUpdate{at.id,*mutation,
          FlowAction{receiver,get.normal,exceptions},calculation,
          FlowAction{result_.properties[result_.properties.size()-2].receiver,normal,exceptions},conversion});
      return;
    }
    if(const auto* deleted=std::get_if<DeleteExpr>(&node)) {
      auto next=Property(at.id,deleted->base,deleted->key,FlowReferenceKind::kWrite,effect,context);
      Link(next,result_.properties.back().receiver);
      if(const auto* key=std::get_if<ComputedKey>(&deleted->key))next=Expr(key->expression,context.Operand(next));
      Link(start,Expr(deleted->base,context.Operand(next)));return;
    }
    if(const auto* member=std::get_if<MemberExpr>(&node)) {
      if (carry == CarryKind::kPayload) {
        Link(start, Expr(member->base, context.Operand(effect)));
        return;
      }
      auto next=Property(at.id,member->base,member->key,FlowReferenceKind::kRead,effect,context,member->lookup);Link(next,result_.properties.back().receiver);
      if(const auto* key=std::get_if<ComputedKey>(&member->key))next=Expr(key->expression,context.Operand(next));
      Link(start,Expr(member->base,context.Operand(next)));return;
    }
    if (const auto* member = assignment ? std::get_if<MemberTarget>(&assignment->target) : nullptr) {
      // Native super acquires its base before the RHS. Make this effect
      // visible to the same snapshot-motion proof used by ordinary operands.
      const bool super = assignment->lookup == analysis::PropertyLookup::kSuper;
      auto next=Property(at.id,member->base,member->key,FlowReferenceKind::kWrite,effect,context,
          assignment->lookup,super ? std::optional{assignment->value} : std::nullopt);
      const auto receiver=result_.properties.back().receiver;
      Link(next,super ? receiver : Expr(assignment->value,context.Operand(receiver)));
      if(const auto* key=std::get_if<ComputedKey>(&member->key))next=Expr(key->expression,context.Operand(next));
      Link(start,Expr(member->base,context.Operand(next)));return;
    }
    // Children keep language evaluation order, including callee, receiver and
    // assignment RHS. Their commits are distinct from throwing evaluation.
    if(const auto* call=std::get_if<CallExpr>(&node); call && call->array_arguments) {
      RequireTree(CallSpread(tree_.identity.contract)==CallSpreadSemantics::kPrivateArgumentsV1,Error::kOwnership);
      auto carrier=context.Operand(effect,FlowValueUse::kUnmodeled);carrier.expression_role=ExpressionRole::kArgumentCarrier;
      const auto next=Expr(*call->array_arguments,carrier);
      Link(start,Expr(call->callee,context.Operand(next)));return;
    }
    if(const auto* construct=std::get_if<ConstructExpr>(&node))
      if(const auto* arguments=std::get_if<ArrayArguments>(&construct->arguments);
          arguments && arguments->form!=ArrayArgumentForm::kHostConstructApply) {
        auto carrier=context.Operand(effect,FlowValueUse::kUnmodeled);carrier.expression_role=ExpressionRole::kArgumentCarrier;
        const auto next=Expr(arguments->array,carrier);
        Link(start,Expr(construct->constructor,context.Operand(next)));return;
      }
    if(const auto* snapshot=std::get_if<ArgumentSnapshotExpr>(&node)) {
      // The snapshot ABI supplies a slot only when arguments.length exceeds
      // its ordinal (TreePrinter::SnapshotCursor). Its value is conditionally
      // evaluated, including any candidate substituted for the original read.
      // The common graph must expose the bypass to motion/demand/trial analysis;
      // no value-domain proof currently refines the invocation's argument count.
      auto next=effect;
      for(std::uint32_t i=snapshot->slots.count;i>0;--i) {
        const auto branch=New({FlowEventKind::kControl});
        const auto value=tree_.arguments[snapshot->slots.first+i-1];
        const auto read=Expr(value,context.Operand(next));
        Link(branch,read,FlowCompletion::kTaken);Link(branch,next,FlowCompletion::kNotTaken);
        Append(result_.snapshot_slots,FlowSnapshotSlot{at.id,i-1,branch,read,next});
        next=branch;
      }
      Link(start,next);return;
    }
    const auto indexed = projection_.canonical_order ? projection_.canonical_order->Children(at.id) : std::nullopt;
    if (!indexed) {
      child_scratch_.clear();
      VisitExpressionChildren(tree_,node,[&](ExprId child){child_scratch_.push_back(child);});
    }
    const auto children = indexed.value_or(std::span<const ExprId>{child_scratch_});
    auto next=effect;
    if (update) {
      const auto binding = Resolve(update->symbol);
      FlowEvent load{FlowEventKind::kRead, binding, {}, at.id};
      load.discarded = context.discarded;
      load.effect = ExpressionEvaluation::kRequired;
      load.effects = NormalValueEffects(SymbolExpr{update->symbol}, {}, kSourceResourceFailures);
      const auto read = NewRead(load, at.id, context.Exceptions(), context.owner);
      Link(read, effect);
      // The update consumes the value captured before conversion. A callback
      // may change the current cell before successful writeback; rereading at
      // the commit would model another operation. Demand and kinds share this
      // input just as they do for copied iteration environments.
      RequireTree(events_[normal.value].definition.has_value(),Error::kOwnership);
      const FlowCapturedValue captured{read, binding};
      definitions_[events_[normal.value].definition->value].input=captured;
      Append(result_.captured_inputs,FlowCapturedInput{effect,captured});
      Link(read,context.thrown,FlowCompletion::kThrow);next=read;
      RequireTree(numeric_calculation.has_value(),Error::kOwnership);
      Append(result_.numeric_updates,FlowNumericUpdate{at.id,*update,read,
          {effect,*numeric_calculation,context.Exceptions()},
          {*numeric_calculation,normal,context.Exceptions()},
          {normal,context.next,context.Exceptions()}});
    }
    for(auto i=children.rbegin();i!=children.rend();++i) {
      // Comma does not observe its left result; only its right transports the
      // parent's value use. All other operands here feed an actual operation.
      auto use=FlowValueUse::kObserved;
      if(const auto* sequence=std::get_if<SequenceExpr>(&node))
        use=*i==sequence->left?FlowValueUse::kDiscarded:context.value_use;
      next=Expr(*i,context.Operand(next,use));
    }
    Link(start,next);
  }
  void Build(const Statement& at) {
    const auto start=result_.statements[at.id.value];auto context=at.context;context.owner=at.id;
    current_loop_=context.loop_scope;
    if(native_scopes_&&!projection_.source_scopes.loop_owners.empty())
      if(const auto loop=projection_.source_scopes.loop_owners[at.id.value])current_loop_=*loop;
    const auto loop_entry = native_ ? native_->Entry(at.id) : std::nullopt;
    if (native_scopes_ && loop_entry) current_loop_ = *loop_entry;
    context.loop_scope=current_loop_;
    const FlowScopeContext enclosing=context.header?context.header->scope:at.context.owner?statement_scopes_[at.context.owner->value]:FlowScopeContext{IncomingScope{}};
    current_scope_=enclosing;
    if(!context.header && !projection_.omitted[at.id.value])if(const auto* block=std::get_if<BlockStmt>(&tree_.statements[at.id.value].statement))current_scope_=block->scope;
    statement_scopes_[at.id.value]=current_scope_;
    activation_.events[start.value]={enclosing,enclosing};
    if(native_scopes_)activation_.loop_events[start.value]={current_loop_,current_loop_};
    current_owner_=at.id;current_entry_evaluation_=false;events_[start.value].owner=at.id;
    exits_[at.id.value]=context.next;
    if (context.finalizer) {
      if (statement_finalizers_.empty()) statement_finalizers_.resize(tree_.statements.size());
      statement_finalizers_[at.id.value] = context.finalizer;
    }
    const auto projected=[&](const auto& values){return !values.empty()&&bool(values[at.id.value]);};
    if(projected(projection_.initializers)||projected(projection_.forwarded_values)||projected(projection_.loop_declarations))
      events_[start.value].provenance=FlowProvenance::kChanged;
    const auto* retained = retained_syntax_.empty() ? nullptr : &retained_syntax_[at.id.value];
    const bool selected_routing = retained && (retained->wrapper || retained->finalizer || retained->returns || retained->guard ||
        IsRetainedSelectorWrite(tree_.statements[at.id.value].statement));
    if (selected_routing) RequireTree(!projection_.omitted[at.id.value] && !projected(projection_.initializers) &&
        !projected(projection_.forwarded_values) && !projected(projection_.statement_values) &&
        !projected(projection_.undefined_stores) && !projected(projection_.declaration_values) &&
        !projected(projection_.declaration_completions), Error::kOwnership);
    if(projection_.omitted[at.id.value]){events_[start.value].provenance=FlowProvenance::kChanged;events_[start.value].owner.reset();Link(start,context.next);return;}
    if (const auto loop = loop_entry) {
      events_[start.value].provenance=FlowProvenance::kChanged;
      events_[start.value].kind=FlowEventKind::kEnterLoopEnvironment;
      events_[start.value].loop_environment=*loop;
      if(native_scopes_)activation_.loop_events[start.value]={at.context.loop_scope,*loop};
    }
    RequireTree(!result_.statement_semantics[at.id.value],Error::kOwnership);
    result_.statement_semantics[at.id.value]=FlowStatement{at.context.owner};
    Append(result_.statement_order,at.id);
    auto& semantics=*result_.statement_semantics[at.id.value];
    semantics.retention=selected_routing?FlowStatementRetention::kRequired:context.retention;
    semantics.normal_exit=context.next;
    if(!projection_.statement_values.empty())if(const auto value=projection_.statement_values[at.id.value]) {
      events_[start.value].provenance=FlowProvenance::kChanged;
      semantics.entry_value=*value;auto evaluation=context;
      RequireTree(discarded_.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
      evaluation.discarded=DiscardedId{static_cast<std::uint32_t>(discarded_.size())};Append(discarded_,{at.id});
      evaluation.entry_evaluation=true;evaluation.value_use=FlowValueUse::kDiscarded;
      Link(start,Expr(*value,evaluation));return;
    }
    if(!projection_.declaration_completions.empty())if(const auto& completion=projection_.declaration_completions[at.id.value]) {
      events_[start.value].provenance=FlowProvenance::kChanged;
      const bool initialize=completion->kind==DeclarationCompletionKind::kInitialize;
      std::optional<DiscardedId> id;
      auto evaluation=context;evaluation.value_use=FlowValueUse::kDiscarded;
      if(completion->evaluation) {
        RequireTree(discarded_.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
        id=DiscardedId{static_cast<std::uint32_t>(discarded_.size())};
        Append(discarded_,{at.id,ExpressionEvaluation::kInert,
            initialize?std::optional{Resolve(completion->binding)}:std::nullopt,completion->evaluation});
        evaluation.discarded=id;
      }
      const auto commit=Define(completion->binding,initialize?FlowDefinitionKind::kUndefined:FlowDefinitionKind::kUndefinedStore,
          {},{},at.id,{},FlowWriteEffect::kInert,id,context.Exceptions(),context.owner);
      Link(commit,context.next);evaluation.next=commit;
      Link(start,completion->evaluation?Expr(*completion->evaluation,evaluation):commit);return;
    }
    if(!projection_.declaration_values.empty())if(const auto& value=projection_.declaration_values[at.id.value]) {
          events_[start.value].provenance=FlowProvenance::kChanged;
          RequireTree(discarded_.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
          const DiscardedId id{static_cast<std::uint32_t>(discarded_.size())};Append(discarded_,{at.id});
          auto evaluation=context;evaluation.discarded=id;evaluation.value_use=FlowValueUse::kDiscarded;
          if(value->target) {
            // The statement discards its result, but the retained assignment
            // consumes the RHS value. Only a later store-elision pass may
            // turn that operand into a discarded value.
            evaluation.value_use=FlowValueUse::kObserved;
            const auto commit=Define(*value->target,FlowDefinitionKind::kAssignment,CopyValue(value->value),
                value->value,at.id,{},FlowWriteEffect::kInert,id,
                context.Exceptions(),context.owner);
            evaluation.next=commit;Link(commit,context.next);
          }
          Link(start,Expr(value->value,evaluation));return;
        }
    std::visit([&](const auto& node){
      using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,BlockStmt>) {
        if(context.header) {Link(start,Sequence(at.id,0,node.child_count,context,at.id));return;}
        const auto entered=New({FlowEventKind::kEnterScope,{},{},{},node.scope});
        auto next=New({FlowEventKind::kLeaveScope,{},{},{},node.scope});Link(next,context.next);
        scope_lifetimes_[node.scope.value]=ScopeBindingLifetime{node.scope,entered,next};
        activation_.events[entered.value]={enclosing,node.scope};activation_.events[next.value]={node.scope,enclosing};
        if(at.context.owner && std::holds_alternative<SwitchStmt>(tree_.statements[at.context.owner->value].statement)) {
          const auto owner=*at.context.owner;
          exits_[owner.value]=next;
          PhaseArena clause_rows;
          std::pmr::vector<Point> bodies(node.child_count, &clause_rows);
          auto continuation=next;auto fallback=next;
          for(auto c=node.child_count;c-->0;) {
            const auto id=tree_.children[node.first_child+c];
            const auto& clause=std::get<SwitchCaseStmt>(tree_.statements[id.value].statement);
            RequireTree(!projection_.omitted[id.value],Error::kUnsupportedSyntax);
            bodies[c]=Stmt(id,context.Child(continuation,at.id,FlowStatementRetention::kRequired));continuation=bodies[c];
            if(!clause.condition)fallback=continuation;
          }
          continuation=fallback;
          for(auto c=node.child_count;c-->0;) {
            const auto& clause=std::get<SwitchCaseStmt>(tree_.statements[tree_.children[node.first_child+c].value].statement);
            if(!clause.condition)continue;
            const auto branch=New({FlowEventKind::kTruthBranch,{},{},*clause.condition});
            const auto matched = clause.matched ? Expr(*clause.matched, context.Operand(bodies[c])) : bodies[c];
            const auto missed = clause.missed ? Expr(*clause.missed, context.Operand(continuation)) : continuation;
            Link(branch, matched, FlowCompletion::kTaken);
            Link(branch, missed, FlowCompletion::kNotTaken);
            continuation=Expr(*clause.condition,context.Operand(branch));
          }
          Link(entered,continuation);Link(start,entered);return;
        }
        if (retained && retained->finalizer) {
          // Only the original close-success arms enter these qualified tests.
          // An unselected completion has no effect in this private finalizer.
          for (std::uint32_t j = 0; j < node.child_count; ++j) {
            const auto guard = tree_.children[node.first_child + j];
            RequireTree(retained_syntax_[guard.value].guard && retained_handlers_[*retained_syntax_[guard.value].guard],
                Error::kOwnership);
            auto arm = context.Child(terminal_, at.id, FlowStatementRetention::kRequired);
            arm.thrown = *retained_handlers_[*retained_syntax_[guard.value].guard];
            Stmt(guard, arm);
          }
          Link(start, context.next);
          return;
        }
        const auto body=loop_bodies_.empty()?std::nullopt:loop_bodies_[at.id.value];
        const auto first=body?body->first:0;
        const auto tail=projection_.loops?projection_.loops->tail_starts[at.id.value]:std::nullopt;
        if(body||tail)events_[start.value].provenance=FlowProvenance::kChanged;
        next=Sequence(at.id,first,tail.value_or(node.child_count),context.Operand(next),at.id);
        if(body&&body->retained)next=Stmt(*body->retained,context.Child(next,at.id,FlowStatementRetention::kRequired));
        if (const auto parameter = catch_parameters_.empty() ? std::nullopt : catch_parameters_[at.id.value]) {
          const auto initialized=Define(*parameter,FlowDefinitionKind::kCatch);
          definitions_.back().catch_entry=start;
          if(result_.original&&!result_.original->catches.empty()) {
            const auto& caught=result_.original->catches[parameter->value];
            if(caught&&caught->body==at.id&&Resolve(*parameter)==*parameter)
              definitions_.back().original_catch=&*caught;
          }
          Link(initialized,next);next=initialized;
        }
        Link(entered,next);Link(start,entered);
      } else if constexpr(std::is_same_v<T,ExpressionStmt>) {
        RequireTree(discarded_.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
        const DiscardedId id{static_cast<std::uint32_t>(discarded_.size())};
        Append(discarded_,{at.id});
        auto evaluation=context;evaluation.discarded=id;evaluation.value_use=FlowValueUse::kDiscarded;Link(start,Expr(node.expression,evaluation));
      }
      else if constexpr(std::is_same_v<T,DeclarationStmt>) {
        if(!projection_.undefined_stores.empty())if(const auto target=projection_.undefined_stores[at.id.value]) {
          events_[start.value].provenance=FlowProvenance::kChanged;
          const auto commit=Define(*target,FlowDefinitionKind::kUndefinedStore,{},{},at.id,{},FlowWriteEffect::kInert,{},context.Exceptions(),context.owner);
          Link(start,commit);Link(commit,context.next);return;
        }
        auto evaluation=context;
        std::optional<DiscardedId> id;
        const bool private_binding=!projection_.private_bindings.empty() && projection_.private_bindings[Resolve(node.symbol).value];
        if(node.initializer) {
          RequireTree(discarded_.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
          id=DiscardedId{static_cast<std::uint32_t>(discarded_.size())};
          Append(discarded_,{at.id,private_binding?ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired,Resolve(node.symbol),node.initializer});
          evaluation.discarded=id;
        }
        auto commit=Define(node.symbol,node.initializer?FlowDefinitionKind::kInitializer:FlowDefinitionKind::kUndefined,
            node.initializer?CopyValue(*node.initializer):std::nullopt,node.initializer,at.id,{},
            private_binding?FlowWriteEffect::kInert:FlowWriteEffect::kObservable,id,context.Exceptions(),context.owner);
        WriteAction(definitions_.back(),FlowAction{commit,context.next,context.Exceptions()});
        if(node.initializer&&!private_binding)events_[commit.value].effect=ExpressionEvaluation::kRequired;
        Link(commit,context.next);
        Link(start,node.initializer?Expr(*node.initializer,evaluation.Operand(commit)):commit);
      } else if constexpr(std::is_same_v<T,IfStmt>) {
        semantics.entry_value=node.condition;auto evaluation=context.Operand(New({FlowEventKind::kTruthBranch,{},{},node.condition}));
        evaluation.entry_evaluation=true;const auto branch=evaluation.next;Link(start,Expr(node.condition,evaluation));
        const auto arm=[&](StmtId child) {
          if(context.header&&context.header->retained==child)return context.next;
          return Stmt(child,context.Child(context.next,at.id,context.header?FlowStatementRetention::kOptional:FlowStatementRetention::kRequired));
        };
        Link(branch,arm(node.consequent),FlowCompletion::kTaken);
        if (!retained || !retained->guard)
          Link(branch,node.alternate?arm(*node.alternate):context.next,FlowCompletion::kNotTaken);
      } else if constexpr(std::is_same_v<T,SwitchStmt>) {
        Link(start,Stmt(node.body,context.Child(context.next,at.id,FlowStatementRetention::kRequired)));
      } else if constexpr(std::is_same_v<T,SwitchCaseStmt>) {
        Link(start,Stmt(node.body,context.Child(context.next,at.id)));
      } else if constexpr(std::is_same_v<T,ForOfStmt>) {
        RequireTree(node.binding==ForOfBinding::kAssignment && result_.original && result_.original->iterations && at.id.value<result_.iterations.size(),Error::kUnsupportedSyntax);
        // Each throwing native action has its own Before/Commit/exception port.
        // NextRead is once per acquisition; repetition goes to NextCall.
        std::array<FlowIterationEvent,kForOfEventCount> ports;
        for(std::uint32_t i=0;i<ports.size();++i) {
          const auto kind=static_cast<ForOfEventKind>(i);const auto before=New(),commit=New();
          ports[i]={kind,before,commit,context.thrown};Link(before,commit);
          if(kind!=ForOfEventKind::kDoneDecision) {
            events_[before.value].kind=FlowEventKind::kEvaluation;
            events_[before.value].effect=ExpressionEvaluation::kRequired;
            events_[before.value].effects=CallbackEffects();Link(before,context.thrown,FlowCompletion::kThrow);
          }
        }
        const auto done=ports[static_cast<unsigned>(ForOfEventKind::kDoneDecision)].commit;
        const auto value=ports[static_cast<unsigned>(ForOfEventKind::kValueRead)].before;
        const auto next=ports[static_cast<unsigned>(ForOfEventKind::kNextCall)].before;
        const auto acquire=ports[static_cast<unsigned>(ForOfEventKind::kAcquire)].before;
        const auto write=New({FlowEventKind::kEnumerationBind});
        const auto commit=Define(node.target,FlowDefinitionKind::kAssignment,{},{},at.id,{},FlowWriteEffect::kObservable,{},context.Exceptions(),at.id);
        definitions_.back().iteration=at.id;
        const auto close=Close(at.id,analysis::PendingCompletionKind::kThrow,context.thrown,context.thrown,FlowCompletion::kThrow);
        const auto thrown=result_.iteration_closes[close].entry;
        Reference(write,Resolve(node.target),FlowReferenceKind::kWrite,at.id,FlowExceptionContext{thrown,context.throw_cleanup},at.id);
        WriteAction(definitions_.back(),FlowAction{write,commit,{thrown,context.throw_cleanup}});
        events_[write.value].effects=SourceEffects{analysis::LanguageEffect::kLexicalWrite,analysis::LanguageEffect::kNone,analysis::ExceptionalCompletion::kMayThrow};events_[write.value].effect=ExpressionEvaluation::kRequired;
        Link(write,commit);Link(write,thrown,FlowCompletion::kThrow);
        std::optional<FlowIteratorAwait> await;
        for(std::uint32_t i=0;i<static_cast<std::uint32_t>(ForOfEventKind::kDoneDecision);++i) {
          Point successor = ports[i+1].before;
          if (ports[i].kind == ForOfEventKind::kNextCall && node.mode == analysis::IteratorMode::kAsync) {
            await = IteratorAwait(New(), context.thrown);
            Link(await->resumed, successor);
            successor = await->before;
          }
          Link(ports[i].commit, successor);
        }
        Link(ports[static_cast<std::size_t>(ForOfEventKind::kValueRead)].commit,write);Link(done,context.next,FlowCompletion::kTaken);Link(done,value,FlowCompletion::kNotTaken);
        repeats_[at.id.value]=next;exits_[at.id.value]=context.next;
        auto body_context=context.Child(next,at.id,FlowStatementRetention::kRequired);body_context.thrown=thrown;body_context.iteration=at.id;
        RequireTree(!context.finalizer,Error::kUnsupportedSyntax);
        if(context.iteration && !result_.original->iterations->view.completion_ports) {
          // A nearer catch handles failures of this iterator before the
          // enclosing iterator sees them. Chained closes still need ports.
          const auto& parent=result_.iterations[context.iteration->value];
          RequireTree(parent && parent->throw_close<result_.iteration_closes.size(),Error::kOwnership);
          RequireTree(!context.throw_cleanup && context.thrown!=result_.iteration_closes[parent->throw_close].entry,
              Error::kUnsupportedSyntax);
        }
        const auto body=Stmt(node.body,body_context);Link(commit,body);
        const auto rhs=Expr(node.iterable,context.Operand(acquire));Link(start,rhs);
        semantics.progress=FlowStatementProgress::kMayRepeat;semantics.repeat_point=next;semantics.entry_value=node.iterable;
        result_.iterations[at.id.value]=FlowIteration{at.id,rhs,done,write,commit,body,context.next,context.thrown,context.throw_cleanup,ports,close,context.iteration,await};
      } else if constexpr(std::is_same_v<T,ForInStmt>) {
        RequireTree(node.binding == ForInBinding::kAssignment, Error::kUnsupportedSyntax);
        // RHS once; exhaustion bypasses PutValue entirely. Continue returns to
        // next, never acquisition. The source target may still fail its TDZ
        // check, so the key definition follows successful PutValue only.
        const auto acquire=New({FlowEventKind::kEnumerationAcquire});
        const auto acquire_commit=New();
        const auto advance=New({FlowEventKind::kEnumerationNext});
        const auto next_commit=New();
        const auto done=New({FlowEventKind::kControl});
        const auto write=New({FlowEventKind::kEnumerationBind});
        const auto commit=Define(node.key,FlowDefinitionKind::kAssignment,{},{},at.id,{},
            FlowWriteEffect::kObservable,{},context.Exceptions(),at.id);
        definitions_.back().enumeration=FlowEnumerationDefinition{at.id,{}};
        // Availability is queried at PutValue, before its successful definition.
        Reference(write,Resolve(node.key),FlowReferenceKind::kWrite,at.id,
            context.Exceptions(),at.id);
        WriteAction(definitions_.back(),FlowAction{write,commit,context.Exceptions()});
        for(const auto event:{acquire,advance}) {
          events_[event.value].effects=CallbackEffects();
          events_[event.value].effect=ExpressionEvaluation::kRequired;
          Link(event,context.thrown,FlowCompletion::kThrow);
        }
        events_[write.value].effects=SourceEffects{analysis::LanguageEffect::kLexicalWrite,
            analysis::LanguageEffect::kNone,analysis::ExceptionalCompletion::kMayThrow};
        events_[write.value].effect=ExpressionEvaluation::kRequired;
        Link(write,context.thrown,FlowCompletion::kThrow);Link(write,commit);
        repeats_[at.id.value]=advance;
        semantics.progress=FlowStatementProgress::kMayRepeat;semantics.repeat_point=advance;
        semantics.entry_value=node.object;
        const auto rhs=Expr(node.object,context.Operand(acquire));
        Link(start,rhs);
        Link(acquire,acquire_commit);Link(acquire_commit,advance);
        Link(advance,next_commit);Link(next_commit,done);
        Link(done,context.next,FlowCompletion::kTaken);
        Link(done,write,FlowCompletion::kNotTaken);
        const auto body=Stmt(node.body,context.Child(advance,at.id,FlowStatementRetention::kRequired));
        Link(commit,body);
        result_.enumerations[at.id.value]=FlowEnumeration{at.id,rhs,acquire,acquire_commit,advance,next_commit,
            done,write,commit,body,context.next,context.thrown,context.throw_cleanup};
      } else if constexpr(std::is_same_v<T,LoopStmt>) {
        semantics.progress=FlowStatementProgress::kMayRepeat;semantics.repeat_point=start;
        if(projection_.loops)if(const auto& program=projection_.loops->conditions[at.id.value]) {
          events_[start.value].provenance=FlowProvenance::kChanged;
          // Consume the printer's immutable completion program. Condition and
          // increment execute outside the body activation; the retained arm
          // executes once inside it. Never rediscover an opcode/tree pattern.
          const auto condition=New(),increment=New();
          const auto members = native_ ? native_->Members(at.id) : std::span<const std::uint32_t>{};
          if (native_scopes_ && !members.empty()) {
            const auto* parent=std::get_if<StmtId>(&context.loop_scope);
            loop_scopes_.push_back({at.id, parent ? std::optional{*parent} : std::nullopt});
            context.loop_scope=at.id;current_loop_=at.id;
            activation_.loop_events[start.value]={at.id,at.id};
            activation_.loop_events[condition.value]={at.id,at.id};activation_.loop_events[increment.value]={at.id,at.id};
          }
          auto exit=context.next;
          if (native_scopes_ && !members.empty()) {
            FlowEvent leave{FlowEventKind::kLeaveLoopEnvironment};leave.loop_environment=at.id;exit=New(leave);
            activation_.loop_events[exit.value]={at.id,ExitedLoopScope{at.id}};Link(exit,context.next);exits_[at.id.value]=exit;
          }
          const auto entry_copy = IterationCopies(at.id, condition, members);
          const auto repeat_copy = IterationCopies(at.id, increment, members);
          const auto repeat=repeat_copy?repeat_copy->start:increment;
          repeats_[at.id.value]=repeat;semantics.repeat_point=condition;
          if (loop_bodies_.empty()) {
            // Only a projected condition owns these body and phase rows.
            loop_bodies_.resize(tree_.statements.size());
            Resize(result_.loops, tree_.statements.size());
          }
          loop_bodies_[program->header.value]=LoopBodyProgram{program->header_count,program->body};
          auto update=context.Child(condition,at.id);
          update.header = &headers_.emplace_front(HeaderProgram{at.id, LoopCompletionTransfer::kContinue, {}, condition, enclosing});
          if(const auto& transition=projection_.loops->transitions[at.id.value])
            Link(increment,Sequence(transition->block,transition->first,transition->end,update,at.id));
          else Link(increment,condition);
          const auto body=Stmt(node.body,context.Child(repeat,at.id,FlowStatementRetention::kRequired));
          auto predicate=context.Child(body,at.id);
          predicate.header = &headers_.emplace_front(HeaderProgram{at.id, LoopCompletionTransfer::kBreak, program->body, exit, enclosing});
          Link(condition,Sequence(program->header,0,program->header_count,predicate,at.id));Link(start,entry_copy?entry_copy->start:condition);
          result_.loops[at.id.value]=FlowLoop{condition,body,increment,exit,
              entry_copy?std::optional{entry_copy->start}:std::nullopt,repeat_copy?std::optional{repeat_copy->start}:std::nullopt,
              entry_copy?std::optional{entry_copy->allocation}:std::nullopt,repeat_copy?std::optional{repeat_copy->allocation}:std::nullopt};return;
        }
        Link(start,Stmt(node.body,context.Child(start,at.id,FlowStatementRetention::kRequired)));
      }
      else if constexpr(std::is_same_v<T,BreakStmt>) {
        semantics.completion=FlowStatementCompletion::kJump;
        if(context.header) {
          const bool local = projection_.loops && projection_.loops->Header(node.target).local_gate;
          RequireTree((local || context.header->loop==node.target) &&
                      context.header->transfer==LoopCompletionTransfer::kBreak,Error::kOwnership);
          Abrupt(start,local ? exits_[node.target.value] : context.header->exit,context,
                 FlowCompletion::kJump,analysis::PendingCompletionKind::kBreak,node.target);
        } else Abrupt(start,exits_[node.target.value],context,FlowCompletion::kJump,analysis::PendingCompletionKind::kBreak,node.target);
      }
      else if constexpr(std::is_same_v<T,ContinueStmt>) {
        semantics.completion=FlowStatementCompletion::kJump;
        if(context.header) {
          RequireTree(context.header->loop==node.target && context.header->transfer==LoopCompletionTransfer::kContinue,Error::kOwnership);
          Abrupt(start,context.header->exit,context,FlowCompletion::kJump,analysis::PendingCompletionKind::kContinue,node.target);
        } else Abrupt(start,repeats_[node.target.value],context,FlowCompletion::kJump,analysis::PendingCompletionKind::kContinue,node.target);
      }
      else if constexpr(std::is_same_v<T,ReturnStmt>) {
        semantics.completion=FlowStatementCompletion::kAbrupt;
        // Async notification belongs to its verified settlement boundary and
        // receives the Promise. Never attach it here to the resolution value;
        // RecoveryFlowInputs checks the raw protocol for this immutable input.
        if(tree_.concurrent && !tree_.concurrent->Async()) {
          // A pending return first runs enclosing finally clauses. Only the
          // surviving completion notifies; overriding/throwing cleanup bypasses
          // this port. The result was evaluated and retained before cleanup.
          const auto returned=New();Link(returned,terminal_,FlowCompletion::kReturn);
          const auto notified=New({FlowEventKind::kConcurrentNotification});Link(notified,returned);
          events_[notified.value].effects=SourceEffects{
              analysis::LanguageEffect::kConcurrentNotification|analysis::LanguageEffect::kUserCode,
              analysis::LanguageEffect::kNone,analysis::ExceptionalCompletion::kImpossible};
          events_[notified.value].effect=ExpressionEvaluation::kRequired;
          const auto pending=New();
          if (!notified_closes_.empty() && notified_closes_[at.id.value]) {
            RequireTree(context.iteration && context.iteration == notified_closes_[at.id.value] &&
                !context.finalizer, Error::kOwnership);
            semantics.abrupt = pending;
            const auto handler = CloseFailureTarget(*context.iteration, context.thrown);
            const auto close = Close(*context.iteration, analysis::PendingCompletionKind::kBreak,
                notified, handler, FlowCompletion::kJump);
            Link(pending, result_.iteration_closes[close].entry, FlowCompletion::kJump);
          } else Abrupt(pending,notified,context,FlowCompletion::kReturn);
          if(!statement_actions_.empty())statement_actions_[at.id.value]=FlowStatementAction{OriginalStatementKind::kReturn,{returned,terminal_,{}}};
          if(!statement_notifications_.empty())statement_notifications_[at.id.value]=FlowOriginalAction{notified,returned,{}};
          Link(start,node.value?Expr(*node.value,context.Operand(pending)):pending);
        } else {
          auto returned=New();
          if (retained && retained->returns) {
            RequireTree(context.iteration && !context.finalizer && !tree_.derived_protocol &&
                context.iteration->value < iteration_scopes_.size() && iteration_scopes_[context.iteration->value] &&
                !iteration_scopes_[context.iteration->value]->loop, Error::kOwnership);
            const auto index = *retained->returns;
            const auto& route = result_.original->iterations->retained_returns[index];
            const auto& native = *result_.original->iterations->view.closes[route.close.value];
            RequireTree(result_.original->iterations->statements[native.protocol.value] == context.iteration &&
                !retained_handlers_[index] && native.pending.kind == analysis::PendingCompletionKind::kBreak,
                Error::kOwnership);
            const auto handler = CloseFailureTarget(*context.iteration, context.thrown);
            retained_handlers_[index] = handler;
            semantics.abrupt = returned;
            const auto close = Close(*context.iteration, native.pending.kind, result_.statements[route.guard.value],
                handler, FlowCompletion::kJump);
            Link(returned, result_.iteration_closes[close].entry, FlowCompletion::kJump);
          } else Abrupt(returned,terminal_,context,FlowCompletion::kReturn);
          auto operand = context.Operand(returned);
          if (tree_.derived_protocol) {
            // [[Construct]] validates completion after the body, outside its
            // catches. A certified bare return uses its saved receiver operand
            // as a representation of that check, outside the body catch too.
            RequireTree(!context.finalizer && (context.thrown == terminal_ || node.implicit_receiver) &&
                        (!node.implicit_receiver || (node.value && !context.iteration)),
                        Error::kOwnership);
            if (node.implicit_receiver) {
              operand.thrown = terminal_;
              operand.throw_cleanup.reset();
            }
            events_[returned.value].effects =
                SourceEffects{analysis::LanguageEffect::kGuard,
                              analysis::LanguageEffect::kGuard,
                              analysis::ExceptionalCompletion::kMayThrow};
            events_[returned.value].effect = ExpressionEvaluation::kRequired;
            Link(returned, terminal_, FlowCompletion::kThrow);
          }
          if (!statement_actions_.empty()) statement_actions_[at.id.value] = FlowStatementAction{
              OriginalStatementKind::kReturn, {returned,
                  context.finalizer ? std::nullopt : std::optional{terminal_}, operand.Exceptions()}};
          Link(start,node.value?Expr(*node.value,operand):returned);
        }
      } else if constexpr(std::is_same_v<T,ThrowStmt>) {
        semantics.completion=FlowStatementCompletion::kAbrupt;
        const auto thrown=New();Link(thrown,context.thrown,FlowCompletion::kThrow);
        events_[thrown.value].thrown_value=node.value;
        if(!statement_actions_.empty())statement_actions_[at.id.value]=FlowStatementAction{OriginalStatementKind::kThrow,{thrown,{}, context.Exceptions()}};
        Link(start,Expr(node.value,context.Operand(thrown)));
      }
      else if constexpr(std::is_same_v<T,TryStmt>) {
        RecordYieldThrowRelay(at.id, context);
        auto normal=context.next,thrown=context.thrown;auto cleanup=context.finalizer;
        auto throw_cleanup=context.throw_cleanup;
        if (retained && retained->wrapper) {
          RequireTree(node.finalizer && !node.handler && !context.finalizer, Error::kOwnership);
          semantics.completion = FlowStatementCompletion::kCleanup;
          Stmt(*node.finalizer, context.Child(context.next, at.id, FlowStatementRetention::kRequired));
        } else if(node.finalizer) {
          // Conservative cleanup routes do not yet prove exact completion
          // substitution. Publish that capability gap, never guess a shape.
          semantics.completion=FlowStatementCompletion::kCleanup;
          const auto resume=New();Link(resume,context.next);Link(resume,dispatch_,FlowCompletion::kConservativeCleanup);
          cleanup=Stmt(*node.finalizer,context.Child(resume,at.id,FlowStatementRetention::kRequired));normal=*cleanup;thrown=*cleanup;throw_cleanup=cleanup;
          // A pending exception resumes at the enclosing handler. Return
          // and nonlocal jumps can unwind further, but never enter a sibling
          // cleanup. Only explicit transfer targets need the shared dispatch.
          Link(resume,context.thrown,FlowCompletion::kConservativeCleanup);
          if (context.finalizer && *context.finalizer != context.thrown)
            Link(resume,*context.finalizer,FlowCompletion::kConservativeCleanup);
        }
        if(node.handler) {
          auto caught=context.Child(normal,at.id,FlowStatementRetention::kRequired);caught.thrown=thrown;caught.finalizer=cleanup;caught.throw_cleanup=throw_cleanup;
          const auto handler=Stmt(node.handler->body,caught);
          // CatchClause creates its environment before InitializeBinding.
          // Publish the initialization inside the handler's activation, so all
          // consumers share the same ordering on every exceptional entry.
          if (catch_parameters_.empty()) catch_parameters_.resize(tree_.statements.size());
          catch_parameters_[node.handler->body.value]=node.handler->parameter;
          thrown=handler;
        }
        auto protected_body=context.Child(normal,at.id,FlowStatementRetention::kRequired);protected_body.thrown=thrown;protected_body.finalizer=cleanup;
        protected_body.throw_cleanup=node.handler ? std::nullopt : throw_cleanup;
        Link(start,Stmt(node.body,protected_body));
      } else if constexpr(std::is_same_v<T,DebuggerStmt>) {
        events_[start.value].effect=ExpressionEvaluation::kRequired;Link(start,context.next);
        if(!statement_actions_.empty())statement_actions_[at.id.value]=FlowStatementAction{
            OriginalStatementKind::kNormal,{start,context.next,context.Exceptions()}};
      }
      else {static_assert(std::is_same_v<T,UnrecoveredStmt>);throw Error::kUnsupportedSyntax;}
    },tree_.statements[at.id.value].statement);
  }
  FlowScopeContext current_scope_=IncomingScope{};
  FlowLoopContext current_loop_=UnmodeledScope{};
  bool native_scopes_=false;
  FlowScopes& activation_;
  std::pmr::vector<FlowLoopMember> loop_scopes_{&rows_};
  std::optional<StmtId> current_owner_;
  bool current_entry_evaluation_=false;
  RecoveryFlowInputs::GuardIndex local_guards_;
  std::span<const FlowOptionalId<analysis::OpId>> parameter_guards_;
  const MethodRecovery::OriginalGraph* base_;
  IntrinsicEffectsIndex* intrinsics_;
  MethodRecovery* method_;
  FlowTraversal::Replay* replay_;
  const FunctionTree& tree_;LegacyFlowProjection projection_;
  std::vector<FlowEvent> events_;std::vector<FlowEdge> edges_;
  std::size_t event_cursor_ = 0, edge_cursor_ = 0;
  struct YieldThrowEntry { FlowPoint incoming; FlowExceptionContext outside; };
  std::pmr::vector<YieldThrowEntry> yield_throw_entries_{&rows_};
  std::pmr::vector<std::optional<FlowOriginalAction>> statement_notifications_{&rows_};
  std::pmr::vector<std::optional<FlowStatementAction>> statement_actions_{&rows_};
  std::pmr::vector<Point> exits_{&rows_};
  // Header programs are rare and immutable. Context copies borrow stable
  // addresses until the builder drains its stack, including nested loops.
  std::pmr::forward_list<HeaderProgram> headers_{&rows_};
  std::pmr::vector<Task> tasks_{&rows_};
  std::pmr::vector<FlowOptionalId<Point>> statement_finalizers_{&rows_};
  std::pmr::vector<ExprId> child_scratch_{&rows_};
  struct RetainedSyntax {
    std::optional<std::size_t> returns, guard;
    bool wrapper = false, finalizer = false;
  };
  std::pmr::vector<std::optional<StmtId>> notified_closes_{&rows_};
  std::pmr::vector<RetainedSyntax> retained_syntax_{&rows_};
  std::pmr::vector<std::optional<Point>> retained_handlers_{&rows_};
  std::pmr::vector<std::uint8_t> seen_{&rows_};std::vector<FlowDefinition> definitions_;
  std::pmr::vector<FlowOptionalId<ExprId>> projected_reads_{&rows_};
  std::pmr::vector<ReadState> projected_read_states_{&rows_};
  std::pmr::vector<std::optional<StmtId>> initializers_{&rows_};
  std::pmr::vector<std::optional<SymbolId>> catch_parameters_{&rows_};
  std::pmr::vector<std::optional<ScopeBindingLifetime>> scope_lifetimes_{&rows_};
  std::pmr::vector<FlowScopeContext> statement_scopes_{&rows_};
  using NativeLoopPlan = MethodRecovery::NativeLoopPlan;
  std::optional<NativeLoopPlan> local_plan_;
  const NativeLoopPlan* native_ = nullptr;
  std::pmr::vector<std::optional<LoopBodyProgram>> loop_bodies_{&rows_};
  std::pmr::vector<Point> repeats_{&rows_};
  std::pmr::vector<std::optional<IterationEnclosure>> iteration_scopes_{&rows_};
  std::pmr::map<NativeCloseRouteKey,Point,NativeCloseRouteLess> close_routes_;
  std::vector<DiscardedEvaluation> discarded_;
  std::vector<FlowReference> references_;
  std::vector<FlowNameReference> names_;
  Point entry_{},terminal_{},dispatch_{};
  CarriedRecoveryIndex carried_;
  bool carries_current_ = false;
  RecoveryFlow& result_;
};
}
std::optional<FlowOriginalAction> FindClassMemberExceptionAction(
    const RecoveryFlow& flow, analysis::OpId member) {
  if (!flow.original || member.value >= flow.original->operations.size()) return {};
  const auto owner = flow.original->operations[member.value].evidence.Read().class_member_owner;
  if (!owner || owner->value >= flow.original_actions.size()) return {};
  const auto& action = flow.original_actions[owner->value];
  if (!action) return {};
  return FlowOriginalAction{action->before, {}, action->exceptions};
}
const FlowReference* FindFlowOriginalCellReference(const RecoveryFlow& flow,analysis::OpId operation) {
  if(!flow.original||!flow.original->cells||operation.value>=flow.original_cell_references.size())return nullptr;
  const auto& cells=*flow.original->cells;
  if(operation.value>=cells.references.size()||!cells.references[operation.value])return nullptr;
  const auto& original=*cells.references[operation.value];const auto current=flow.original_cell_references[operation.value];
  if(!current||current->value>=flow.references.size()||original.cell.value>=cells.bindings.size())return nullptr;
  const auto& cell=cells.bindings[original.cell.value];const auto& reference=flow.references[current->value];
  if (const auto* access = PendingOriginalCellAccess(*flow.original, operation)) {
    // The independently checked generation proof binds this occurrence to
    // private storage. It has no scope presence in the installed local.
    return access->cell == original.cell && reference.binding == access->binding &&
        reference.site == FlowReferenceSite{original.expression} &&
        reference.kind == (original.kind == CellAccessKind::kLoad ? FlowReferenceKind::kRead : FlowReferenceKind::kWrite) &&
        flow.BindingPresence(access->binding, reference.point, FlowScopePhase::kBefore) == FlowUnitPresence::kActive
        ? &reference : nullptr;
  }
  if(cell.binding.value>=flow.bindings.size()||reference.binding!=cell.binding||reference.site!=FlowReferenceSite{original.expression}||
      reference.kind!=(original.kind==CellAccessKind::kLoad?FlowReferenceKind::kRead:FlowReferenceKind::kWrite))return nullptr;
  return HasOriginalCellAt(flow, original.cell, reference.point) ? &reference : nullptr;
}
bool HasOriginalCellAt(const RecoveryFlow& flow, CellId id, FlowPoint point) {
  if (!flow.original || !flow.original->cells || id.value >= flow.original->cells->bindings.size() ||
      point.value >= flow.events.size()) return false;
  const auto& cell = flow.original->cells->bindings[id.value];
  if (cell.binding.value >= flow.bindings.size()) return false;
  // Identity is separate from initialized value and external visibility. A
  // projected unit needs its own correspondence; a value alias cannot borrow
  // the original cell's read/write effects or exception location.
  const auto& binding=flow.bindings[cell.binding.value];
  if(id.value>=flow.original_cell_units.size()||!flow.original_cell_units[id.value])return false;
  const auto& unit=*flow.original_cell_units[id.value];
  const auto origin=std::holds_alternative<analysis::EnvironmentId>(cell.storage.environment)?std::optional{cell.scope}:std::nullopt;
  if(unit.original!=origin||unit.current!=binding.lifetime||unit.allocation!=binding.allocation||
      unit.original_activation!=cell.activation)return false;
  return flow.BindingPresence(cell.binding,point,FlowScopePhase::kBefore)==FlowUnitPresence::kActive;
}
std::optional<FlowPoint> FindOriginalPhase(const RecoveryFlow& flow,analysis::WorkBlockId block,
    analysis::ExceptionPhase phase,std::optional<analysis::OpId> operation) {
  if(!flow.original||block.value>=flow.original->phases.size()||block.value>=flow.original_phases.size())return {};
  const auto& original=flow.original->phases[block.value];
  if(original.phase!=phase||original.operation!=operation)return {};
  const auto& current=flow.original_phases[block.value];
  if(current)if(const auto* point=std::get_if<FlowPoint>(&*current))return *point;
  return {};
}
static bool MatchesControlPhase(const RecoveryFlow& flow,analysis::WorkBlockId block,
    analysis::ExceptionPhase phase,analysis::OpId operation) {
  if(!flow.original||block.value>=flow.original->phases.size()||block.value>=flow.original_phases.size())return false;
  const auto& original=flow.original->phases[block.value];const auto& current=flow.original_phases[block.value];
  if(original.phase!=phase||original.operation!=operation||!current)return false;
  const auto* control=std::get_if<FlowControlPhase>(&*current);
  if(!control||control->operation!=operation)return false;
  return true;
}
static FlowControlDomains ControlDomains(const FlowOriginalControl& control, TruthDomains truth) {
  const auto& test = *control.test;
  const auto evaluated = truth & test.evaluated;
  return {evaluated, evaluated & test.true_values, evaluated & test.true_values.Complement()};
}
std::optional<FlowOriginalControl> FindOriginalControlPhase(const RecoveryFlow& flow,analysis::WorkBlockId block,
    analysis::ExceptionPhase phase,analysis::OpId operation) {
  if (!MatchesControlPhase(flow, block, phase, operation)) return {};
  const auto occurrence=FindFlowOriginalControl(flow,operation);
  if(!occurrence||!occurrence->test)return {};
  return occurrence;
}
// Raw value identity belongs to the method. Invocation and commit
// correspondence belong to the current projection, including on an index hit.
static bool MatchesResultOccurrence(const RecoveryFlow& flow, analysis::OpId operation,
                                    const OriginalResult& result) {
  const auto& occurrence=*flow.original_results[operation.value];
  if(occurrence.expression!=result.expression||result.expression.value>=flow.expressions.size())return false;
  const auto& raw=flow.original->operations[operation.value];
  if(raw.completion==OriginalCompletionBoundary::kInvocationBinding) {
    if(operation.value>=flow.original_invocations.size()||!raw.evidence.Read().invocation_parameter||flow.original_invocations[operation.value]!=raw.evidence.Read().invocation_parameter)return false;
    if(result.commit) {
      if(result.commit->value>=flow.original_phases.size()||result.commit->value>=flow.original->phases.size())return false;
      const auto& raw_phase=flow.original->phases[result.commit->value];
      if(raw_phase.phase!=analysis::ExceptionPhase::kCommit||raw_phase.operation!=result.commit_owner)return false;
      const auto& phase=flow.original_phases[result.commit->value];
      const auto* entry=phase?std::get_if<FlowInvocationPhase>(&*phase):nullptr;
      if(!entry||entry->parameter!=*raw.evidence.Read().invocation_parameter)return false;
    }
  } else if(result.commit&&FindOriginalPhase(flow,*result.commit,analysis::ExceptionPhase::kCommit,result.commit_owner)!=occurrence.normal)return false;
  return true;
}
std::optional<OriginalResult> FindFlowOriginalResult(const RecoveryFlow& flow,analysis::OpId operation) {
  if(!flow.original||operation.value>=flow.original_results.size()||!flow.original_results[operation.value])return {};
  const auto result=FindOriginalResult(*flow.original,operation);if(!result)return {};
  if (!MatchesResultOccurrence(flow, operation, *result)) return {};
  return result;
}
namespace {
FlowOriginalProofState OriginalIncomingState(const RecoveryFlow& flow, const analysis::IncomingKey& incoming,
    std::span<const TruthDomains> truths, analysis::MethodAnalysisContext::Recovery::ProofIndex::Row* prior = nullptr) {
  using State=FlowOriginalProofState;
  // Consume the verified decision-owner correspondence. This withdraws an
  // incoming certificate when its controlling input has no current occurrence;
  // source definition placement and the joint completion/provenance solver
  // still own path, execution-count and operand-identity obligations. An
  // unconditional incoming edge is not a second control-shape admission rule.
  const auto* edge=std::get_if<analysis::EdgeId>(&incoming);if(!edge)return State::kAvailable;
  if(!flow.original||edge->value>=flow.original->edges.size()||
      flow.original->edge_controls.size()!=flow.original->edges.size())return State::kUnavailable;
  const auto owner=flow.original->edge_controls[edge->value];
  if(!owner)return State::kAvailable;
  const auto control = FindFlowOriginalControl(flow, *owner);
  if (!control) return State::kUnavailable;
  if (control->test && !flow.original->phases.empty() &&
      !MatchesControlPhase(flow, flow.original->edges[edge->value].source,
                           analysis::ExceptionPhase::kCommit, *owner)) return State::kUnavailable;
  // Unmodeled tests retain the coarse input-identity contract. A proved pure
  // component instead consumes its qualified input/path domain. Source guard,
  // occurrence count, completion and provenance remain joint-solver duties.
  if(!control->test)return State::kAvailable;
  if(truths.empty())truths=flow.normal_truths;
  if(control->expression.value>=truths.size())return State::kUnavailable;
  const auto truth = truths[control->expression.value];
  if (truth.Empty()) return State::kPending;
  if (prior && prior->evaluated == truth) return prior->decision;
  const auto domains = ControlDomains(*control, truth);
  const auto kind = flow.original->edges[edge->value].kind;
  const bool excluded = (kind == analysis::FlowEdgeKind::kTaken && domains.true_values.Empty()) ||
      (kind == analysis::FlowEdgeKind::kFallthrough && domains.false_values.Empty());
  const auto decision = excluded ? State::kUnreachable : State::kAvailable;
  if (prior) {
    prior->evaluated = truth;
    prior->decision = decision;
  }
  return decision;
}
bool OriginalHandlerAvailable(const RecoveryFlow& flow,analysis::WorkBlockId handler) {
  return FindOriginalPhase(flow,handler,analysis::ExceptionPhase::kCatch)&&handler.value<flow.original_handlers.size()&&
      flow.original_handlers[handler.value]==FlowOriginalRouteCoverage::kComplete;
}
}
std::optional<FlowOriginalResult> FindFlowOriginalGuard(const RecoveryFlow& flow,analysis::OpId id) {
  if(!flow.original||id.value>=flow.original->operations.size())return {};
  const auto& operation=flow.original->operations[id.value];
  if(operation.life!=analysis::ValueLife::kLive||!operation.evidence.Read().initialized_guard)return {};
  const auto& guard=*operation.evidence.Read().initialized_guard;
  const auto result=FindOriginalResult(*flow.original,guard.load);
  if(!result||result->value!=guard.value||!FindFlowOriginalCellReference(flow,guard.load)||
      guard.load.value>=flow.original_actions.size())return {};
  const auto& action=flow.original_actions[guard.load.value];
  if(!action||!action->normal)return {};
  return FlowOriginalResult{result->expression,action->before,*action->normal};
}
std::optional<FlowNumberIdentity> FindFlowOriginalNumberIdentity(const RecoveryFlow& flow,analysis::OpId id) {
  if(!flow.original || id.value>=flow.original->operations.size())return {};
  const auto& raw=*flow.original;const auto& operation=raw.operations[id.value];
  if(operation.life!=analysis::ValueLife::kLive || !operation.evidence.Read().number_identity || operation.use_count!=1 ||
      operation.evidence.Read().number_identity->input!=operation.first_use || operation.first_use.value>=raw.uses.size())return {};
  const auto& identity=*operation.evidence.Read().number_identity;const auto& use=raw.uses[identity.input.value];
  const auto* owner=std::get_if<analysis::OpId>(&use.owner);
  if(use.life!=analysis::ValueLife::kLive || !owner || *owner!=id ||
      !OriginalOperandKinds(raw,use.operand).IsNumber() || operation.intrinsic_expression ||
      operation.result_expression!=identity.expression || identity.expression.value>=flow.expressions.size() ||
      identity.expression.value>=flow.normal_exits.size())return {};
  // A literal/read replacement can have no intrinsic action. Its actual
  // value-entry/normal ports still exist, and the shared provenance dependency
  // withdraws the exclusion if that replacement changes the held input.
  // The value can also have been dead and omitted altogether. A Number
  // identity has no physical conversion to preserve in that case. Keep the
  // expression dependency, with no invented execution point or normal commit.
  return FlowNumberIdentity{identity.expression,flow.normal_exits[identity.expression.value] ?
      std::optional{flow.expressions[identity.expression.value]} : std::nullopt};
}
std::optional<FlowOriginalControl> FindFlowOriginalControl(const RecoveryFlow& flow,analysis::OpId id) {
  if(!flow.original||id.value>=flow.original->operations.size()||id.value>=flow.original_controls.size())return {};
  const auto& operation=flow.original->operations[id.value];const auto& occurrence=flow.original_controls[id.value];
  if(operation.life!=analysis::ValueLife::kLive||!operation.control||!occurrence||
      occurrence->expression!=operation.control->expression||occurrence->kind!=operation.control->kind||occurrence->test!=operation.control->test||
      occurrence->expression.value>=flow.expressions.size()||occurrence->expression.value>=flow.normal_exits.size()||
      flow.normal_exits[occurrence->expression.value]!=occurrence->normal||
      flow.expressions[occurrence->expression.value]!=occurrence->entry)return {};
  return occurrence;
}
std::optional<FlowControlDomains> OriginalControlDomains(const RecoveryFlow& flow,analysis::OpId id,std::span<const TruthDomains> truths) {
  const auto control=FindFlowOriginalControl(flow,id);if(!control||!control->test)return {};
  if(truths.empty())truths=flow.normal_truths;
  if(control->expression.value>=truths.size())return {};
  return ControlDomains(*control, truths[control->expression.value]);
}
NormalValueDomain OriginalControlResultDomains(const RecoveryFlow& flow,analysis::OpId id,std::span<const TruthDomains> truths) {
  const auto control=FindFlowOriginalControl(flow,id);
  if(!control||!control->test)return {};
  if (truths.empty()) truths = flow.normal_truths;
  if (control->expression.value >= truths.size()) return {};
  const auto domains = ControlDomains(*control, truths[control->expression.value]);
  if (domains.evaluated.Empty()) return {};
  switch(control->test->outcome) {
    case PureTruthOutcome::kDecision:return {};
    case PureTruthOutcome::kInput:
      if(control->expression.value>=flow.normal_kinds.size())return {};
      return {flow.normal_kinds[control->expression.value],domains.evaluated};
    case PureTruthOutcome::kBoolean: {
      TruthDomains result;
      if(!domains.true_values.Empty())result|=TruthDomains::Truthy();
      if(!domains.false_values.Empty())result|=TruthDomains::One(TruthDomain::kFalsy);
      return {analysis::ValueKinds::Boolean(),result};
    }
  }
  throw TreeStructureError::kUnsupportedSyntax;
}
std::optional<analysis::OpId> OriginalDefinitionControl(const RecoveryFlow& flow,const OriginalSourceDefinition& definition) {
  const analysis::IncomingKey* incoming=nullptr;
  if(const auto* phi=std::get_if<OriginalPhiDefinition>(&definition.origin))incoming=&phi->incoming;
  if(const auto* saved=std::get_if<OriginalSavedDefinition>(&definition.origin))incoming=std::get_if<analysis::IncomingKey>(&saved->placement);
  const auto* edge=incoming?std::get_if<analysis::EdgeId>(incoming):nullptr;
  if(!edge||!flow.original||edge->value>=flow.original->edge_controls.size())return {};
  return flow.original->edge_controls[edge->value];
}
FlowOriginalDefinitionProof OriginalDefinitionProof(const RecoveryFlow& flow,const OriginalSourceDefinition& definition,std::span<const TruthDomains> truths) {
  using State=FlowOriginalProofState;
  if(!flow.original)return {};
  const auto opaque = [&](analysis::ValueId value) {
    return value.value < flow.carried_opaque_values.size() && flow.carried_opaque_values[value.value];
  };
  if (const auto* phi = std::get_if<OriginalPhiDefinition>(&definition.origin); phi && opaque(phi->value)) return {};
  if (const auto* saved = std::get_if<OriginalSavedDefinition>(&definition.origin))
    if (const auto* value = std::get_if<analysis::ValueId>(&saved->operand); value && opaque(*value)) return {};
  if(const auto* result=std::get_if<OriginalResultDefinition>(&definition.origin)) {
    const auto verified=FindFlowOriginalResult(flow,result->operation);
    return verified&&verified->value==result->value&&verified->expression==definition.input?
        FlowOriginalDefinitionProof{State::kAvailable,verified->kinds}:FlowOriginalDefinitionProof{};
  }
  if(const auto* caught=std::get_if<OriginalCatchDefinition>(&definition.origin))
    if(!OriginalHandlerAvailable(flow,caught->handler))return {};
  if(const auto* phi=std::get_if<OriginalPhiDefinition>(&definition.origin))
    if(const auto state=OriginalIncomingState(flow,phi->incoming,truths);state!=State::kAvailable)return {state,{}};
  if(const auto* saved=std::get_if<OriginalSavedDefinition>(&definition.origin))
    if(const auto* incoming=std::get_if<analysis::IncomingKey>(&saved->placement))
      if(const auto state=OriginalIncomingState(flow,*incoming,truths);state!=State::kAvailable)return {state,{}};
  return {State::kAvailable,OriginalDefinitionKinds(*flow.original,definition)};
}
analysis::ValueKinds OriginalDefinitionKinds(const RecoveryFlow& flow,const OriginalSourceDefinition& definition,std::span<const TruthDomains> truths) {
  return OriginalDefinitionProof(flow,definition,truths).kinds;
}
analysis::ValueKinds OriginalCatchKinds(const RecoveryFlow& flow,const OriginalCatchBinding& caught) {
  if(!OriginalHandlerAvailable(flow,caught.handler))return {};
  RequireTree(caught.value.value<flow.original->values.size(),Error::kOwnership);
  return flow.original->values[caught.value.value].domain;
}
std::variant<RecoveryFlow,TreeStructureError> BuildRecoveryFlow(
    const FunctionTree& tree,LegacyFlowProjection projection,RecoveryFlow storage) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionGraph, true);
  try {
    FlowDominanceCache topology(storage);
    FlowBuilder(tree,projection,storage).Run(topology, nullptr);
    return storage;
  }
  catch(const UnpairedExceptionStages&){return Error::kOwnership;}
  catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
void RetainOriginalEvaluation(RecoveryFlow& flow, ExprId expression) {
  RequireTree(expression.value < flow.expressions.size(), TreeStructureError::kOwnership);
  auto& expressions = flow.original_evaluation_demand;
  if (expressions.empty()) expressions.resize(flow.expressions.size());
  expressions[expression.value] = 1;
}
void IndexOriginalEvaluationDemand(RecoveryFlow& flow) {
  std::vector<std::uint8_t>{}.swap(flow.original_evaluation_demand);
  const auto* original = flow.original;
  const bool iteration_reads = original && (!original->enumeration_inputs.empty() ||
      (original->iterations && !original->iterations->inputs.empty()));
  bool exceptional = false;
  for (const auto point : flow.original_exception_evaluations) {
    if (point) { exceptional = true; break; }
  }
  if (!exceptional && !iteration_reads) return;
  auto& expressions = flow.original_evaluation_demand;
  expressions.resize(flow.expressions.size());
  const auto require_expression = [&](ExprId expression) {
    RequireTree(expression.value < expressions.size(), TreeStructureError::kOwnership);
    expressions[expression.value] = 1;
  };
  // Iteration correspondence checks the physical read after the per-step
  // definition. Even an inert read still has that obligation in later plans.
  if (iteration_reads) {
    for (const auto& input : original->enumeration_inputs) {
      require_expression(input.expression);
    }
    if (original->iterations) for (const auto& input : original->iterations->inputs) {
      require_expression(input.expression);
    }
  }
  if (!exceptional) return;
  PhaseArena memory;
  std::pmr::vector<std::uint8_t> points(flow.events.size(), 0, &memory);
  for (const auto point : flow.original_exception_evaluations) {
    if (!point) continue;
    RequireTree(point->value < points.size(), TreeStructureError::kOwnership);
    points[point->value] = 1;
    if (const auto expression = flow.events[point->value].expression) require_expression(*expression);
  }
  // A Before port can precede the event that reads the input. Resolve the
  // actual expression owner once for every consumer of the current flow.
  for (std::size_t i = 0; i < flow.actions.size(); ++i) {
    if (!flow.actions[i]) continue;
    const auto point = flow.actions[i]->before;
    RequireTree(point.value < points.size() && i < expressions.size(), TreeStructureError::kOwnership);
    if (points[point.value]) expressions[i] = 1;
  }
}
namespace {
// Control points and committed writes already own their physical effects.
// Only retention can change here. A missing result requires recomputing
// the intrinsic as well, even for an event without an expression.
std::optional<ExpressionEvaluation> PhysicalRetention(const RecoveryFlow& flow, const FlowEvent& event) {
  if (event.initialized_receiver_read) return {};
  if (event.carried_intrinsic) {
    RequireTree(event.effects.has_value() &&
        (!event.definition || event.definition->value < flow.definitions.size()), Error::kOwnership);
    if (event.definition && flow.definitions[event.definition->value].effect == FlowWriteEffect::kObservable)
      return ExpressionEvaluation::kRequired;
    return event.effects->Evaluation();
  }
  if (event.definition) {
    RequireTree(event.definition->value < flow.definitions.size(), Error::kOwnership);
    // Only private-write analysis may remove an observable commit.
    return flow.definitions[event.definition->value].effect == FlowWriteEffect::kObservable
        ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
  }
  if (event.kind == FlowEventKind::kObjectSpread || event.kind == FlowEventKind::kObjectPrototype)
    return {};
  if (!event.expression || event.kind == FlowEventKind::kTruthBranch || event.kind == FlowEventKind::kNullishBranch)
    return event.effect;
  return {};
}

FlowEventEffects ResolveIntrinsic(const RecoveryFlow& flow, const FunctionTree& tree,
    const FlowEvent& event, const FlowEffectInput& input, FlowEventProof proof) {
  if (event.initialized_receiver_read) return {ExpressionEvaluation::kInert, SourceEffects{}};
  // A spread's action belongs to one property, not to the aggregate's inert
  // fresh allocation. Its descriptor/proxy effects cannot be refined away
  // using the ObjectExpr's allocation-only normal-value rule.
  if(event.kind==FlowEventKind::kObjectSpread || event.kind==FlowEventKind::kObjectPrototype)
    return {ExpressionEvaluation::kRequired,CallbackEffects()};
  const auto kinds=input.normal_kinds.empty()?std::span<const analysis::ValueKinds>(flow.normal_kinds):input.normal_kinds;
  const auto resources=kSourceResourceFailures;
  if(event.kind==FlowEventKind::kPropertyReference) {
    const auto property = event.Property();
    RequireTree(property&&property->reference.value<flow.properties.size(),Error::kOwnership);
    const auto& reference=flow.properties[property->reference.value];
    SourceEffects effects;
    switch(property->phase) {
      case FlowPropertyPhase::kAcquisition:break;
      case FlowPropertyPhase::kReceiver:effects=reference.lookup == analysis::PropertyLookup::kSuper ? CallbackEffects() : NormalPropertyReceiverEffects(reference.base,kinds,resources);break;
      case FlowPropertyPhase::kKey:effects=NormalPropertyKeyEffects(reference.key,kinds,resources);break;
      case FlowPropertyPhase::kAccess:throw Error::kOwnership;
    }
    return {effects.Evaluation(),effects};
  }
  const auto id=*event.expression;const auto& node=tree.expressions[id.value].expression;
  // A non-lazy initialized GetValue cannot throw a TDZ exception.
  // A lazy load still owns its module access, even after initialization.
  if (event.kind == FlowEventKind::kRead) {
    const auto* symbol = std::get_if<SymbolExpr>(&node);
    if (symbol && (input.evaluations[id.value] == ExpressionEvaluation::kInert ||
        (proof.read_completion == FlowReadCompletion::kInitialized &&
         symbol->loading != analysis::ModuleLoading::kLazy)))
      return {ExpressionEvaluation::kInert, SourceEffects{}};
  }
  auto captured=analysis::ValueKinds::Language();
  if(event.kind==FlowEventKind::kEvaluation&&event.input) {
    RequireTree(event.input->value<flow.captured_inputs.size()&&
        (!input.captures||input.captures->sources.size()==flow.captured_inputs.size()),Error::kOwnership);
    captured = input.captures ? input.captures->Resolve(event.input->value)
                              : flow.captured_inputs[event.input->value].kinds;
  }
  const auto intrinsic = input.intrinsics
      ? input.intrinsics->Resolve(tree, id, kinds, resources, captured)
      : NormalValueEffects(node, kinds, resources, captured);
  bool required, normal_store = false;
  if (std::holds_alternative<AssignmentExpr>(node)) {
    const auto store = input.Store(id);
    required = store.evaluation == ExpressionEvaluation::kRequired;
    normal_store = store.normal;
  } else {
    required = intrinsic.Evaluation() == ExpressionEvaluation::kRequired &&
        input.evaluations[id.value] != ExpressionEvaluation::kInert;
  }
  auto effects=required?intrinsic:SourceEffects{};
  if (normal_store) {
    // Successful lexical PutValue is independent of observable write
    // retention and of the RHS's separately evaluated throwing phases.
    effects.before_throw=analysis::LanguageEffect::kNone;
    effects.exceptional=analysis::ExceptionalCompletion::kImpossible;
  }
  if(event.kind==FlowEventKind::kRead&&std::holds_alternative<UpdateExpr>(node))
    effects=NormalValueEffects(SymbolExpr{std::get<UpdateExpr>(node).symbol},{},resources);
  if(event.kind==FlowEventKind::kRead&&proof.read_completion==FlowReadCompletion::kInitialized &&
      !(std::get_if<SymbolExpr>(&node) && std::get<SymbolExpr>(node).loading==analysis::ModuleLoading::kLazy)) {
    required=false;effects=SourceEffects{};
  }
  const auto retention = required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
  if (event.kind == FlowEventKind::kEvaluation)
    return ApplyRecoveryEffectProof(flow, id, proof, retention, effects);
  return {retention, effects};
}
}  // namespace

FlowEventEffects EvaluateFlowEventEffects(const RecoveryFlow& flow,const FunctionTree& tree,
    const FlowEvent& event,const FlowEffectInput& input,FlowEventProof proof) {
  if (const auto retention = PhysicalRetention(flow, event)) return {*retention, event.effects};
  return ResolveIntrinsic(flow, tree, event, input, proof);
}
namespace {
enum class FlowEdgeEditDomain { kStructural, kProof };
void EditFlowEdgeActivity(RecoveryFlow& flow, std::span<const FlowEdgeActivity> edits,
    FlowEdgeEditDomain domain) {
  if (edits.empty()) return;
  RequireTree(flow.linked_edges, TreeStructureError::kOwnership);
  enum class Direction {kIncoming,kOutgoing};
  struct RowEdit {
    FlowPoint point;
    Direction direction;
    std::uint32_t edge;
    auto operator<=>(const RowEdit&) const = default;
  };
  struct LinkWrite { FlowLink* target; FlowLink value; };
  PhaseArena memory;
  std::array<RowEdit,2> single_rows{};
  std::array<LinkWrite,4> single_writes{};
  std::pmr::vector<RowEdit> rows(&memory);
  std::pmr::vector<LinkWrite> writes(&memory);
  const bool single=edits.size()==1;
  if (!single) {
    RequireTree(edits.size()<=flow.edges.size() && edits.size()<=SIZE_MAX/2,
                TreeStructureError::kResourceLimit);
    rows.reserve(edits.size()*2);
  }
  std::size_t added=0,removed=0;
  bool presence_changed=false;
  std::optional<std::uint32_t> previous;
  for (const auto edit:edits) {
    RequireTree(edit.edge<flow.edges.size()&&(!previous||*previous<edit.edge),
                TreeStructureError::kTarget);
    previous=edit.edge;
    const auto& edge=flow.edges[edit.edge];
    presence_changed |= domain==FlowEdgeEditDomain::kStructural && edge.present!=edit.active;
    RequireTree(domain==FlowEdgeEditDomain::kStructural || edge.present, TreeStructureError::kOwnership);
    if (edge.active==edit.active) continue;
    RequireTree(edge.from.value<flow.events.size()&&edge.to.value<flow.events.size(),
                TreeStructureError::kTarget);
    const std::array endpoints{RowEdit{edge.to,Direction::kIncoming,edit.edge},
        RowEdit{edge.from,Direction::kOutgoing,edit.edge}};
    if (single) single_rows=endpoints;
    else rows.insert(rows.end(),endpoints.begin(),endpoints.end());
    added+=edit.active;
    removed+=!edit.active;
  }
  if (added+removed==0 && !presence_changed) return;
  RequireTree(added<=flow.retired_edges && flow.retired_edges<=flow.edges.size() &&
      removed<=flow.edges.size()-flow.retired_edges &&
      flow.edge_activity_revision!=UINT64_MAX,TreeStructureError::kOwnership);
  if (!single) std::sort(rows.begin(),rows.end(),[&](const RowEdit& a,const RowEdit& b){
    return a<b;
  });
  const std::span<const RowEdit> ordered=single && added+removed!=0 ?
      std::span<const RowEdit>(single_rows) : std::span<const RowEdit>(rows);
  std::size_t write_count=0;
  const auto stage=[&](FlowLink& target,FlowLink value) {
    if (target==value) return;
    const LinkWrite write{&target,value};
    if (single) {
      RequireTree(write_count<single_writes.size(),TreeStructureError::kOwnership);
      single_writes[write_count]=write;
    } else writes.push_back(write);
    ++write_count;
  };
  for (std::size_t first=0;first<ordered.size();) {
    const auto [point,direction,id]=ordered[first];
    std::size_t end=first+1;
    while (end<ordered.size()&&ordered[end].point==point&&ordered[end].direction==direction) {
      ++end;
    }
    const bool incoming=direction==Direction::kIncoming;
    auto& node=flow.events[point.value];
    auto* tail=incoming?&node.incoming:&node.outgoing;
    auto current=*tail;
    const auto next=[&](FlowEdge& edge)->FlowLink& {return incoming?edge.incoming:edge.outgoing;};
    // Lists descend by slot. Merge only through the oldest edit in this row;
    // the remaining suffix is still valid and can be linked without scanning.
    for (std::size_t edit=end;edit>first;) {
      const auto slot=ordered[edit-1].edge;
      if (!current||*current<slot) {
        auto& edge=flow.edges[slot];
        RequireTree(!edge.active,TreeStructureError::kTarget);
        stage(*tail,FlowLink(slot));
        tail=&next(edge);
        --edit;
        continue;
      }
      RequireTree(*current<flow.edges.size(),TreeStructureError::kTarget);
      auto& edge=flow.edges[*current];
      auto& after=next(edge);
      RequireTree(edge.active&&(incoming?edge.to:edge.from)==point&&
          (!after||*after<*current),TreeStructureError::kTarget);
      if (*current==slot) --edit;
      else {stage(*tail,current);tail=&after;}
      current=after;
    }
    stage(*tail,current);
    first=end;
  }
  // Preflight the entire commit. No traversal or allocation can fail after
  // the first store, and callers may retry a rejected batch as-is.
  const std::span<const LinkWrite> publication=single ?
      std::span<const LinkWrite>(single_writes).first(write_count) : std::span<const LinkWrite>(writes);
  for (const auto write:publication) *write.target=write.value;
  for (const auto edit:edits) {
    auto& edge = flow.edges[edit.edge];
    edge.active = edit.active;
    if (domain==FlowEdgeEditDomain::kStructural) edge.present = edit.active;
  }
  flow.retired_edges=flow.retired_edges-added+removed;
  ++flow.edge_activity_revision;
}
// Reopening a selected path can insert a slot anywhere in both linked rows.
// Small selections update only affected rows. Large selections use slot
// order to relink in linear time without a second adjacency table.
template <class Selected>
void SelectFlowCompletions(RecoveryFlow& flow, Selected selected) {
  RequireTree(flow.linked_edges, Error::kOwnership);
  constexpr std::size_t kInlineEdits = 8;
  std::array<FlowEdgeActivity,kInlineEdits> edits{};
  std::size_t retired = 0;
  std::size_t changed = 0;
  for (std::size_t i = 0; i < flow.edges.size(); ++i) {
    const auto& edge = flow.edges[i];
    RequireTree(edge.from.value < flow.events.size() && edge.to.value < flow.events.size(), Error::kTarget);
    const bool active = edge.present && selected(i);
    retired += !active;
    if (active != edge.active) {
      RequireTree(edge.present && i<UINT32_MAX, Error::kOwnership);
      if (changed < edits.size()) edits[changed] = {static_cast<std::uint32_t>(i),active};
      ++changed;
    }
  }
  if (!changed) return;
  if (changed<=edits.size()) {
    EditFlowEdgeActivity(flow,std::span(edits).first(changed),FlowEdgeEditDomain::kProof);
    return;
  }
  RequireTree(flow.edge_activity_revision != UINT64_MAX, Error::kResourceLimit);
  for (auto& event : flow.events) { event.incoming.reset(); event.outgoing.reset(); }
  for (std::size_t i = 0; i < flow.edges.size(); ++i) {
    auto& edge = flow.edges[i];
    edge.active = edge.present && selected(i);
    if (!edge.active) continue;
    auto& source = flow.events[edge.from.value];
    auto& target = flow.events[edge.to.value];
    edge.incoming = target.incoming;
    edge.outgoing = source.outgoing;
    source.outgoing = target.incoming = FlowLink(i);
  }
  flow.retired_edges = retired;
  ++flow.edge_activity_revision;
}

// Deleting incoming edges to a sink cannot change paths to other nodes.
// Its old immediate dominator still dominates it, and a surviving direct
// edge prevents any stricter dominator. Preserve the exact DFS sibling
// order too: either the parent still visits the sink first, or the sink
// was already last and deleting visits can only delay its discovery.
bool PreservesTerminalOrder(const RecoveryFlow& flow, const analysis::DominatorTree& tree) {
  const auto& sink = tree.nodes[flow.terminal.value];
  if (!sink.parent) return false;
  const auto parent = sink.parent->value;
  auto edge = flow.events[parent].outgoing;
  if (!edge) return false;
  if (flow.edges[*edge].to == flow.terminal) return true;
  if (sink.end != tree.nodes[parent].end) return false;
  for (edge = flow.edges[*edge].outgoing; edge; edge = flow.edges[*edge].outgoing)
    if (flow.edges[*edge].to == flow.terminal) return true;
  return false;
}
}  // namespace
void ApplyFlowEdgeActivity(RecoveryFlow& flow, std::span<const FlowEdgeActivity> edits) {
  EditFlowEdgeActivity(flow,edits,FlowEdgeEditDomain::kStructural);
}
std::variant<FlowRefinement,TreeStructureError> RefineRecoveryFlowEffects(
    RecoveryFlow& flow,const FunctionTree& tree,std::span<const ExpressionEvaluation> evaluations,
    std::span<const std::uint8_t> normal_stores,
    std::span<const std::uint8_t> executable, IntrinsicEffectsIndex* intrinsics,
    std::span<FlowStoreState> candidate_stores, SolvedEventProofs* proofs,
    FlowDominance* placement) {
  const MethodPerformanceScope performance(MethodPhase::kFlowRefinement, true);
  try {
    RequireTree(executable.empty()||executable.size()==flow.edges.size(),TreeStructureError::kOwnership);
    RequireTree(!proofs || proofs->Matches(flow), TreeStructureError::kOwnership);
    RequireTree(candidate_stores.empty() || candidate_stores.size() == tree.expressions.size(),
                TreeStructureError::kOwnership);
    // The candidate's store column already has a fresh final-decision bit
    // per expression. Independent callers need storage only for inert writes.
    std::optional<PhaseArena> memory;
    std::optional<std::pmr::vector<ExpressionEvaluation>> assignments;
    for(auto& definition:flow.definitions) {
      if(!definition.write || (definition.kind!=FlowDefinitionKind::kAssignment &&
          definition.kind!=FlowDefinitionKind::kInitializer))continue;
      const bool inert=!flow.events[definition.point.value].carried_intrinsic &&
          flow.bindings[definition.binding.value].exposure==FlowBindingExposure::kPrivate &&
          (definition.kind==FlowDefinitionKind::kInitializer || normal_stores[definition.write->value]);
      definition.effect=inert?FlowWriteEffect::kInert:FlowWriteEffect::kObservable;
      const auto evaluation = inert ? ExpressionEvaluation::kInert : ExpressionEvaluation::kRequired;
      if (!candidate_stores.empty()) {
        candidate_stores[definition.write->value].refined = evaluation;
      } else if (inert || assignments) {
        if (!assignments)
          assignments.emplace(tree.expressions.size(), ExpressionEvaluation::kRequired, &memory.emplace());
        (*assignments)[definition.write->value] = evaluation;
      }
    }
    for(auto& discarded:flow.discarded){discarded.effect=ExpressionEvaluation::kInert;}
    FlowEffectInput input{evaluations, normal_stores, {}, {}, {}, intrinsics};
    input.refined_stores = candidate_stores;
    if (assignments) input.assignments = *assignments;
    for (std::size_t i = 0; i < flow.events.size(); ++i) {
      auto& event = flow.events[i];
      if (proofs) {
        const auto proof = proofs->Get(i);
        event.read_completion = proof.read_completion;
        event.original_effect_valid = proof.original_effect_valid;
      }
      if (const auto retention = PhysicalRetention(flow, event)) {
        event.effect = *retention;
      } else {
        const auto effects = ResolveIntrinsic(flow, tree, event, input,
            {event.read_completion, event.original_effect_valid});
        event.effect = effects.retention;
        event.effects = effects.intrinsic;
      }
      if(event.discarded&&event.effect==ExpressionEvaluation::kRequired)
        flow.discarded[event.discarded->value].effect=ExpressionEvaluation::kRequired;
    }
    if (proofs) proofs->Clear();
    if (!flow.linked_edges) {
      // Standalone clients can supply only an edge list. Establish the same
      // linked representation once before applying any completion changes.
      for (auto& event : flow.events) {
        event.incoming.reset();
        event.outgoing.reset();
      }
      flow.retired_edges = 0;
      for (std::size_t i = 0; i < flow.edges.size(); ++i) {
        auto& edge = flow.edges[i];
        if (!edge.active) { ++flow.retired_edges; edge.present = false; continue; }
        RequireTree(edge.from.value < flow.events.size() && edge.to.value < flow.events.size(),
                    TreeStructureError::kTarget);
        edge.incoming = flow.events[edge.to.value].incoming;
        edge.outgoing = flow.events[edge.from.value].outgoing;
        flow.events[edge.to.value].incoming = flow.events[edge.from.value].outgoing = FlowLink(i);
      }
      flow.linked_edges = true;
    }
    const auto selected=[&](std::size_t i) {
      const auto& edge=flow.edges[i];
      if(!executable.empty()&&!executable[i]) return false;
      // Intrinsic completion belongs to this phase. Child/coercion failures
      // keep their own edges even when a lexical read cannot throw TDZ.
      const auto& source=flow.events[edge.from.value];
      return !(edge.completion == FlowCompletion::kThrow &&
          (source.NonThrowingIterationBinding() || (source.expression && source.effects &&
           source.effects->exceptional == analysis::ExceptionalCompletion::kImpossible)));
    };
    if (flow.retired_edges && !executable.empty()) {
      SelectFlowCompletions(flow, selected);
    } else {
      // An initial solve only retires edges. Successors in slot order already
      // skipped earlier withdrawals, so each edge needs just one visit.
      const auto prior_retired = flow.retired_edges;
      const auto* order = placement && placement->verified_links && placement->Matches(flow)
          ? placement->Get() : nullptr;
      const bool sink = order && flow.terminal.value < flow.events.size() &&
          !flow.events[flow.terminal.value].outgoing;
      bool terminal_changed = false;
      for(std::size_t i=0;i<flow.edges.size();++i) {
        auto& edge=flow.edges[i];
        if(!edge.active) continue;
        if(edge.incoming && !flow.edges[*edge.incoming].active)
          edge.incoming=flow.edges[*edge.incoming].incoming;
        if(edge.outgoing && !flow.edges[*edge.outgoing].active)
          edge.outgoing=flow.edges[*edge.outgoing].outgoing;
        if(selected(i)) continue;
        if (order && order->nodes[edge.from.value].begin) {
          if (sink && edge.to == flow.terminal) terminal_changed = true;
          else order = nullptr;
        }
        if(flow.retired_edges==prior_retired)
          RequireTree(flow.edge_activity_revision!=UINT64_MAX,TreeStructureError::kResourceLimit);
        edge.active=false;
        ++flow.retired_edges;
        auto& source=flow.events[edge.from.value];
        auto& target=flow.events[edge.to.value];
        if(source.outgoing==FlowLink(i)) source.outgoing=edge.outgoing;
        if(target.incoming==FlowLink(i)) target.incoming=edge.incoming;
      }
      if (flow.retired_edges != prior_retired) {
        ++flow.edge_activity_revision;
        if (order && (!terminal_changed || PreservesTerminalOrder(flow, *order)))
          placement->topology = flow.TopologyStamp();
      }
    }
    ResolveObjectInstallationActions(tree, flow);
    VerifyObjectInstallationActions(tree, flow);
    return FlowRefinement{};
  }catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}

namespace abcd::analysis {
MethodAnalysisContext::Recovery::NativeLoopPlan::NativeLoopPlan(
    std::span<const Input> source_rows, std::pmr::memory_resource* memory)
    : inputs(source_rows.begin(), source_rows.end(), memory), members(memory), entries(memory) {
  using Error = source::TreeStructureError;
  source::RequireTree(inputs.size() <= UINT32_MAX, Error::kResourceLimit);
  members.reserve(inputs.size());
  bool one_group = true;
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    members.push_back(static_cast<std::uint32_t>(i));
    if (i && (inputs[i].binding <= inputs[i - 1].binding || inputs[i].loop != inputs[0].loop ||
              inputs[i].entry != inputs[0].entry)) one_group = false;
  }
  if (one_group) {
    if (!members.empty()) entries.push_back(0);
    std::reverse(members.begin(), members.end());
    return;
  }
  // Storage aliases must agree on both coordinates. Keep the first
  // occurrence of a resolved binding, as in the former prepend chain.
  std::sort(members.begin(), members.end(), [&](auto a, auto b) {
    return inputs[a].binding == inputs[b].binding ? a < b : inputs[a].binding < inputs[b].binding;
  });
  std::size_t count = 0;
  for (const auto row : members) {
    if (count && inputs[members[count - 1]].binding == inputs[row].binding) {
      source::RequireTree(inputs[members[count - 1]] == inputs[row], Error::kOwnership);
      continue;
    }
    members[count++] = row;
  }
  members.resize(count);
  entries.assign(members.begin(), members.end());
  std::sort(entries.begin(), entries.end(), [&](auto a, auto b) { return inputs[a].entry < inputs[b].entry; });
  count = 0;
  for (const auto row : entries) {
    if (count && inputs[entries[count - 1]].entry == inputs[row].entry) {
      source::RequireTree(inputs[entries[count - 1]].loop == inputs[row].loop, Error::kOwnership);
      continue;
    }
    entries[count++] = row;
  }
  entries.resize(count);
  std::sort(members.begin(), members.end(), [&](auto a, auto b) {
    return inputs[a].loop == inputs[b].loop ? a > b : inputs[a].loop < inputs[b].loop;
  });
}

std::optional<source::StmtId> MethodAnalysisContext::Recovery::NativeLoopPlan::Entry(source::StmtId id) const {
  if (entries.empty() || id < inputs[entries.front()].entry || id > inputs[entries.back()].entry) return {};
  if (entries.size() == 1) return inputs[entries.front()].loop;
  const auto it = std::ranges::lower_bound(entries, id, {}, [&](auto row) { return inputs[row].entry; });
  if (it == entries.end() || inputs[*it].entry != id) return {};
  return inputs[*it].loop;
}

std::span<const std::uint32_t> MethodAnalysisContext::Recovery::NativeLoopPlan::Members(source::StmtId id) const {
  if (members.empty() || id < inputs[members.front()].loop || id > inputs[members.back()].loop) return {};
  if (inputs[members.front()].loop == inputs[members.back()].loop) return members;
  const auto group = std::ranges::equal_range(members, id, {}, [&](auto row) { return inputs[row].loop; });
  return {group.begin(), group.end()};
}

MethodAnalysisContext::Recovery::OriginalGraph::OriginalGraph(
    const source::OriginalFlow* raw, std::pmr::memory_resource* memory)
    : controls(memory), invocations(memory), effects(memory), results(memory), entries(memory) {
  if (!raw) return;
  source::RequireTree(raw->operations.size() <= UINT32_MAX, source::TreeStructureError::kResourceLimit);
  // The planner's arena retains superseded buffers until method exit.
  // Size all operation indexes in the same census.
  std::size_t result_count = 0, effect_count = 0, control_count = 0, invocation_count = 0;
  for (const auto& op : raw->operations) {
    if (op.life != ValueLife::kLive) continue;
    result_count += op.result && op.result_expression;
    effect_count += op.intrinsic_expression.has_value();
    control_count += static_cast<bool>(op.control);
    invocation_count += op.completion == source::OriginalCompletionBoundary::kInvocationBinding;
  }
  results.reserve(result_count);
  effects.reserve(effect_count);
  controls.reserve(control_count);
  invocations.reserve(invocation_count);
  for (std::size_t i = 0; i < raw->operations.size(); ++i) {
    const auto& op = raw->operations[i];
    if (op.life != ValueLife::kLive) continue;
    const OpId id{static_cast<std::uint32_t>(i)};
    if (op.control) controls.push_back(id);
    if (op.intrinsic_expression) effects.push_back(id);
    if (op.completion == source::OriginalCompletionBoundary::kInvocationBinding) invocations.push_back(id);
    if (!op.result || (i < raw->carried_accesses.size() && raw->carried_accesses[i] &&
        raw->carried_accesses[i]->kind == source::OriginalCarriedAccessKind::kSnapshot)) continue;
    if (const auto result = source::FindOriginalResult(*raw, id)) results.push_back({id, *result});
  }
  for (const auto& value : raw->values) {
    if (value.life != ValueLife::kLive) continue;
    const auto* entry = std::get_if<EntryDefinition>(&value.origin);
    if (const auto* parameter = entry ? std::get_if<ParameterEntry>(entry) : nullptr)
      entries.push_back({parameter->index, value.domain});
  }
}

auto MethodAnalysisContext::Recovery::ProofIndex::Resolve(
    const source::RecoveryFlow& flow, const source::FlowDefinition& site, const OriginalGraph& graph) -> Row* {
  const auto& raw = *flow.original;
  const auto& definition = *site.original;
  const auto lookup = [&](auto& rows, const auto& table, auto id) -> Row* {
    const auto index = table.RowIndex(id, definition);
    if (!index) return nullptr;
    if (rows.empty()) rows.resize(table.RowCount());
    return &rows[*index];
  };
  auto* row = site.write && !raw.definitions.empty() ? lookup(writes, raw.definitions, *site.write) :
      site.declaration ? lookup(declarations, raw.declarations, *site.declaration) : nullptr;
  if (!row || row->indexed) return row;
  if (const auto* result = std::get_if<source::OriginalResultDefinition>(&definition.origin)) {
    const auto it = std::lower_bound(graph.results.begin(), graph.results.end(), result->operation.value,
        [](const auto& entry, auto id) { return entry.operation.value < id; });
    // Some independent adapters admit results outside the canonical index.
    if (it == graph.results.end() || it->operation != result->operation) return nullptr;
    row->result = &*it;
    if (it->value.value == result->value && it->value.expression == definition.input)
      row->domain = it->value.kinds;
  } else if (const auto* phi = std::get_if<source::OriginalPhiDefinition>(&definition.origin)) {
    row->opaque = phi->value;
    row->incoming = &phi->incoming;
  } else if (const auto* saved = std::get_if<source::OriginalSavedDefinition>(&definition.origin)) {
    if (const auto* value = std::get_if<ValueId>(&saved->operand)) row->opaque = *value;
    row->incoming = std::get_if<IncomingKey>(&saved->placement);
  } else {
    row->handler = std::get<source::OriginalCatchDefinition>(definition.origin).handler;
  }
  if (row->incoming) row->control = source::OriginalDefinitionControl(flow, definition);
  row->indexed = true;
  return row;
}

source::FlowOriginalDefinitionProof MethodAnalysisContext::Recovery::ProofIndex::Evaluate(
    const source::RecoveryFlow& flow, const source::FlowDefinition& site, Row* row,
    std::span<const source::TruthDomains> truths) {
  using State = source::FlowOriginalProofState;
  if (!row) return source::OriginalDefinitionProof(flow, *site.original, truths);
  if (row->result) {
    const auto op = row->result->operation;
    if (!row->domain || op.value >= flow.original_results.size() || !flow.original_results[op.value] ||
        !source::MatchesResultOccurrence(flow, op, row->result->value)) return {};
  }
  if (row->opaque && row->opaque->value < flow.carried_opaque_values.size() &&
      flow.carried_opaque_values[row->opaque->value]) return {};
  if (row->handler && !source::OriginalHandlerAvailable(flow, *row->handler)) return {};
  if (row->incoming) {
    const auto state = source::OriginalIncomingState(flow, *row->incoming, truths, row);
    if (state != State::kAvailable) return {state, {}};
  }
  // Read a raw operand only after its first admissible occurrence.
  if (!row->domain) row->domain = source::OriginalDefinitionKinds(*flow.original, *site.original);
  return {State::kAvailable, *row->domain};
}

void MethodAnalysisContext::Recovery::OriginalGraph::CollectDomains(
    const source::RecoveryFlow& flow, std::size_t expressions, std::pmr::vector<ValueKinds>& domains,
    const OriginalGraph* index, bool indexed, source::FlowTraversal* ports) {
  // A rejected trial may have populated only a prefix. Retire it even
  // when this candidate has no original operations or no matching sites.
  domains.clear();
  std::size_t next = 0;
  // Merge by exact OpId. An independent graph can contain a row outside
  // the method index, so unmatched rows still use the full raw adapter.
  const auto count = indexed ? index->results.size() : flow.original_results.size();
  for (std::size_t n = 0; n < count; ++n) {
    const auto i = indexed ? index->results[n].operation.value : n;
    const auto& occurrence = flow.original_results[i];
    if (!occurrence) continue;
    // A source edit can withdraw an occurrence even if its raw range
    // cannot be applied. Preserve the subscription before correspondence
    // checks, exactly as in the independent solver.
    if (ports) {
      source::RequireTree(occurrence->expression.value < expressions &&
          occurrence->entry.value < flow.events.size(), source::TreeStructureError::kOwnership);
      ports->BindResult(*occurrence);
    }
    const OpId op{static_cast<std::uint32_t>(i)};
    std::optional<source::OriginalResult> local;
    const source::OriginalResult* raw = nullptr;
    if (indexed) raw = &index->results[n].value;
    else if (index) {
      while (next < index->results.size() && index->results[next].operation.value < i) ++next;
      if (next < index->results.size() && index->results[next].operation == op)
        raw = &index->results[next++].value;
    }
    if (!raw) {
      local = source::FindOriginalResult(*flow.original, op);
      if (!local) continue;
      raw = &*local;
    }
    if (!source::MatchesResultOccurrence(flow, op, *raw)) continue;
    source::RequireTree(occurrence->expression.value < expressions &&
        occurrence->entry.value < flow.events.size() && occurrence->normal.value < flow.events.size(),
        source::TreeStructureError::kOwnership);
    if (raw->kinds.IsEmpty()) continue;
    if (domains.empty()) domains.resize(expressions);
    auto& kinds = domains[occurrence->expression.value];
    kinds = kinds.Join(raw->kinds);
  }
}

source::FlowInitializationProgram MethodAnalysisContext::Recovery::BuildCandidate(
    const source::FunctionTree& tree, source::LegacyFlowProjection projection, Recovery* method,
    source::RecoveryFlow& flow, std::optional<source::FlowInitializationOrder>& placement,
    source::FlowKindScratch* workspace, source::FlowTraversal::Replay& replay) {
  // The graph keeps one address from construction through the last consumer
  // of its conservative order. No proof survives into the next trial here.
  source::FlowDominanceCache topology(flow, method && method->topology.Index() ? &method->topology : nullptr);
  {
    const source::MethodPerformanceScope performance(source::MethodPhase::kProjectionGraph, true);
    if (method)
      source::RequireTree(projection.checked_inputs == &method->inputs &&
          method->inputs.Matches(tree, projection.original), source::TreeStructureError::kOwnership);
    // Property placement and phase ownership are candidate facts. Only
    // reserve from syntax. Omitted or replaced sites need not match it.
    if (method && method->base && method->base->property_sites <= flow.properties.max_size())
      flow.properties.reserve(method->base->property_sites);
    auto* compare = method && replay.HasBase() ? &replay : nullptr;
    source::FlowBuilder(tree, projection, flow, method, compare).Run(
        topology, workspace ? &workspace->graph : nullptr);
    replay.Seal(flow);
  }
  auto prepared = source::BuildFlowInitializationProgram(flow, &placement,
      method ? method->TopologyFor(flow) : nullptr, &topology,
      workspace ? &workspace->binding_buffers.initialization : nullptr,
      source::FlowObservationLayout::kInitializedPrefix);
  if (const auto* error = std::get_if<source::TreeStructureError>(&prepared)) throw *error;
  auto program = std::get<source::FlowInitializationProgram>(std::move(prepared));
  if (!method || !program.states) return program;
  method->EnsureGrounded().initialization.Compact(program, flow.references);
  return program;
}

void MethodAnalysisContext::Recovery::Grounded::InitializationPlan::Compact(
    source::FlowInitializationProgram& program, std::span<const source::FlowReference> references) {
  using Id = source::FlowInitializationId;
  using Literal = source::FlowInitializationValue;
  using Error = source::TreeStructureError;
  source::RequireTree(program.Covers(references.size()), Error::kOwnership);
  references = references.subspan(program.initialized_prefix);
  // A failed candidate may have replaced the graph but not yet published
  // its slicing map. Do not trust that map on the next attempt.
  bool reuse = ready_ && slots_.size() == program.states;
  ready_ = false;
  possible_.Begin(program.states);
  bool guarded = true;
  for (const auto& clause : program.clauses) {
    source::RequireTree(clause.target.value < program.states, Error::kOwnership);
    if (const auto* id = std::get_if<Id>(&clause.input)) {
      source::RequireTree(id->value < program.states, Error::kOwnership);
      guarded &= clause.completion.has_value();
      // Self support adds neither a witness nor a new demand. Keep the
      // actual clause and its guard in the dynamic initialization program.
      if (id->value != clause.target.value) possible_.Connect(id->value, clause.target.value);
    } else {
      const auto* literal = std::get_if<Literal>(&clause.input);
      source::RequireTree(literal != nullptr, Error::kOwnership);
      possible_.Seed(clause.target.value, Initialization{
          static_cast<std::uint8_t>(*literal == Literal::kInitialized ? 2 : 1)});
    }
  }
  const auto singleton = [](Initialization value) {
    return value.bits == 1 || value.bits == 2;
  };
  // A change from Initialized to Uninitialized changes the payload,
  // not the set of producers needed by the dynamic solve.
  reuse &= guarded == guarded_;
  std::size_t first_changed = order_.size();
  if (reuse) {
    possible_.Solve([&](Initialization before, Initialization after) {
      return !guarded || singleton(before) == singleton(after);
    }, [&](std::uint32_t consumer) {
      const auto slot = slots_[consumer];
      if (slot && *slot < first_changed) first_changed = *slot;
    });
  } else {
    possible_.Solve();
  }
  const auto fold = [&](source::FlowInitializationInput& input, std::uint32_t id) {
    const auto value = possible_.Value(id);
    if (!singleton(value)) return false;
    input = value.bits == 2 ? Literal::kInitialized : Literal::kUninitialized;
    return true;
  };
  const auto trim = [&](std::size_t keep) {
    while (order_.size() > keep) {
      slots_[order_.back().id].reset();
      order_.pop_back();
    }
  };
  const auto retain = [&](std::uint32_t id) {
    auto& slot = slots_[id];
    if (!slot) {
      slot = source::FlowLink{order_.size()};
      order_.push_back({id, 0});
    }
    return *slot;
  };
  // A reached read has an incoming witness. Never turn a rootless cycle,
  // a mixed domain or a conditional write observation into a literal.
  std::size_t matched = 0;
  bool observed = false;
  for (std::size_t i = 0; i < program.observations.size(); ++i) {
    auto& input = program.observations[i];
    auto* id = std::get_if<Id>(&input);
    if (!id) continue;
    source::RequireTree(id->value < program.states, Error::kOwnership);
    if (references[i].kind == source::FlowReferenceKind::kRead && fold(input, id->value)) continue;
    if (!observed && !reuse) {
      slots_.assign(program.states, source::FlowLink{});
      order_.clear();
      order_.reserve(std::min(program.states, program.observations.size()));
    }
    observed = true;
    // Remap in first-use order. Previously remapped observations can only
    // reference this matched prefix, even if a later root changes.
    if (reuse) {
      const auto slot = slots_[id->value];
      if (!slot || *slot >= roots_ || *slot > matched) {
        trim(matched);
        reuse = false;
      } else {
        if (*slot == matched) ++matched;
        id->value = *slot;
        continue;
      }
    }
    id->value = retain(id->value);
  }
  if (!observed) {
    program.clauses.clear();
    program.states = 0;
    return;
  }
  std::size_t resume = 0;
  if (!reuse || matched != roots_) {
    if (reuse) trim(matched);
    roots_ = order_.size();
  } else {
    // The solver reported the earliest changed expansion in the old
    // order. Matching roots certify that its discovery prefix still holds.
    resume = first_changed;
    if (resume < order_.size()) {
      // Keep pending rows discovered by the certified prefix. Discard all
      // later discoveries, including unsupported cycles after a deletion.
      trim(resume ? order_[resume - 1].frontier : roots_);
    }
  }
  // A guarded transfer witnesses its predecessor's entry. A singleton
  // payload needs no further dynamic subscription. retain can grow order_.
  for (auto i = resume; i < order_.size(); ++i) {
    possible_.VisitInputs(order_[i].id, [&](std::uint32_t from) {
      if (!guarded || !singleton(possible_.Value(from))) retain(from);
    });
    order_[i].frontier = static_cast<std::uint32_t>(order_.size());
  }
  std::size_t kept = 0;
  for (auto& clause : program.clauses) {
    const auto target = slots_[clause.target.value];
    if (!target) continue;
    if (auto* id = std::get_if<Id>(&clause.input)) {
      if (!clause.completion || !fold(clause.input, id->value)) {
        const auto slot = slots_[id->value];
        source::RequireTree(slot.has_value(), Error::kOwnership);
        id->value = *slot;
      }
    }
    clause.target.value = *target;
    if (&program.clauses[kept] != &clause) program.clauses[kept] = clause;
    ++kept;
  }
  program.clauses.resize(kept);
  program.states = order_.size();
  guarded_ = guarded;
  ready_ = true;
}
}  // namespace abcd::analysis
