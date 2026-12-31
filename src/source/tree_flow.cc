// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_installation.h"
#include "private_literal_steps.h"
#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "../analysis/value_edits.h"
#include "object_member_placements.h"
#include "assignment_values.h"
#include "tree_flow.h"
#include "tree_scope_rows.h"
#include "forward_control.h"
#include "forward_prefix.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>

#include "carried_declarations.h"
#include "carried_lifetimes.h"
#include "carried_slot.h"
#include "capture_tree.h"
#include "cell_lifetime.h"
#include "checked_read_event.h"
#include "class_inner_scope.h"
#include "completion_tree.h"
#include "concurrent_tree.h"
#include "derived_native_protocol.h"
#include "environment_renewal_binding.h"
#include "evaluation_liveness.h"
#include "exception_tree.h"
#include "for_in_emission.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "guarded_catch_verification.h"
#include "literal_field_forest.h"
#include "logical_evaluation.h"
#include "phase_corridor.h"
#include "logical_regions.h"
#include "phased_parameter_defaults.h"
#include "parameter_expression_tree.h"
#include "switch_region.h"
#include "switch_syntax.h"
#include "tree_checks.h"
#include "tree_correspondence.h"
#include "recovery_scratch.h"
#include "tree_edge_flow.h"

namespace abcd::source {
void TreeFlow::SetInitializer(analysis::OpId operation, PropertyId property) {
  if (initializers.empty()) initializers.resize(expressions.size());
  initializers[operation.value] = property;
}
TreeAssemblyFacts::TreeAssemblyFacts(const analysis::ValueProgram& graph,
    const ControlPlan& control, const EvaluationPlan& evaluation,
    const ExceptionTreeInput* exceptions, std::span<const SelectionRegion> selections,
    ForOfEmissionView* iteration, ForInEmissionView* enumeration, const CompletionPlan* completions)
    : graph_(graph), control_(control), evaluation_(evaluation), exceptions_(exceptions),
      iterator_plan_(evaluation.for_of.get()), value_revision_(graph.revision),
      cfg_revision_(graph.cfg_revision), selections_(selections), iteration_(iteration),
      enumeration_(enumeration), completions_(completions) {}

bool TreeAssemblyFacts::Matches(const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const ExceptionTreeInput* exceptions) const {
  if (&graph != &graph_ || &control != &control_ || &evaluation != &evaluation_ ||
      graph.revision != value_revision_ || graph.cfg_revision != cfg_revision_ ||
      evaluation.revision != value_revision_ || evaluation.cfg_revision != cfg_revision_ ||
      control.revision != value_revision_ || control.cfg_revision != cfg_revision_ ||
      evaluation.for_of.get() != iterator_plan_ || (exceptions == nullptr) != (exceptions_ == nullptr))
    return false;
  if (exceptions && &exceptions->control != &exceptions_->control) return false;
  if (completions_ && (!exceptions || &exceptions->regions != &exceptions_->regions ||
      completions_->revision != value_revision_ || completions_->cfg_revision != cfg_revision_)) return false;
  if (enumeration_ && (!exceptions || &exceptions->regions != &exceptions_->regions ||
      !evaluation.for_in || !evaluation.for_in_events)) return false;
  if (!iteration_) return true;
  if (!exceptions || !exceptions->for_of || !exceptions_->for_of) return false;
  // WithResultStages copies the descriptor, retaining the same borrowed
  // phase and ownership facts. Moving an emission view requires those facts.
  const auto& source = *exceptions->for_of;
  const auto& built = *exceptions_->for_of;
  return source.MatchesTreeEvaluation(graph, evaluation) && &source.body == &built.body &&
      &source.input.flow == &built.input.flow && &source.regions == &built.regions &&
      &source.control == &built.control && &source.ownership == &built.ownership &&
      source.contract == built.contract;
}

std::span<const SelectionRegion> TreeAssemblyFacts::Selections() const { return selections_; }
ForOfEmissionView* TreeAssemblyFacts::TakeIteration() { return std::exchange(iteration_, nullptr); }
ForInEmissionView* TreeAssemblyFacts::TakeEnumeration() { return std::exchange(enumeration_, nullptr); }

bool MatchesTreeValue(const analysis::ValueProgram& graph, const FunctionTree& tree,
    const TreeFlow& flow, analysis::ValueId value, const TreeExpression& syntax) {
  using namespace analysis;
  const auto& definition = graph.values[value.value];
  if (const auto* entry = std::get_if<EntryDefinition>(&definition.origin))
    return !CheckTreeEntryOperand(tree, *entry, definition.domain, syntax);
  const auto* result = std::get_if<OpResult>(&definition.origin);
  if (result && flow.receivers[result->op.value] != ReceiverValue::kNone)
    return !CheckTreeReceiverOperand(tree.owner, syntax);
  const auto* symbol = std::get_if<SymbolExpr>(&syntax);
  if (!symbol) return false;
  std::optional<SymbolId> binding;
  if (result) binding = flow.snapshots[result->op.value];
  else if (std::holds_alternative<PhiDefinition>(definition.origin)) binding = flow.phis[value.value];
  else if (std::holds_alternative<CatchDefinition>(definition.origin)) binding = flow.catch_parameters[value.value];
  return binding && *binding == symbol->symbol;
}

namespace {
using Error = TreeFlowError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct FlowFailure { TreeFlowError kind; TreeLocation location; };
struct TreeRegion {
  ControlId entry;
  StmtId block;
  std::uint32_t first_child = 0;
  std::optional<ControlId> stop = std::nullopt;
  std::optional<std::uint32_t> end_child = std::nullopt;
};
class FlowCheck {
  // Verification-only tables die with this traversal.
  PhaseArena verification_;
  template <class T> void ScratchArray(std::pmr::vector<T>& values, std::size_t count) {
    values.resize(count);
  }
  std::pmr::vector<std::optional<std::uint32_t>> switch_entries_{&verification_}, switch_tests_{&verification_};
  std::pmr::vector<std::optional<StmtId>> switch_statements_{&verification_};
  struct IterationPayloadCheck {ForOfExitPayload expected;ExprId expression;TreeLocation location;};
  std::pmr::vector<IterationPayloadCheck> iteration_payloads_{&verification_};
  mutable TreeLocation location_;
  struct LocationScope {
    const FlowCheck& owner; TreeLocation previous;
    LocationScope(const FlowCheck& o, TreeLocation location) : owner(o), previous(o.location_) { o.location_ = location; }
    ~LocationScope() { owner.location_ = previous; }
  };
  TreeLocation At(analysis::OpId id) const { return OperationLocation(graph_, id, tree_.method); }
  void Require(bool condition, Error error) const {
    if (!condition) throw FlowFailure{error, location_};
  }
 public:
  FlowCheck(const analysis::ValueProgram& graph, const ControlPlan& control,
      const EvaluationPlan& evaluation, const FunctionTree& tree,
      const CompletionTreeView& sequences,
      std::span<const ScopeId> expression_scopes,
      const ExceptionTreeInput* exceptions, const CarriedExpressionCells* incoming,
      const TreeAssemblyFacts* assembly)
      : graph_(graph), control_(control), evaluation_(evaluation), tree_(tree), exceptions_(exceptions), incoming_carriers_(incoming), sequences_(sequences), expression_scopes_(expression_scopes) {
    VerifyRenewalTopologyInput(graph);
    VerifyGuardedCatchInput(graph.guarded_catches);
    VerifyPhasedDefaultInput(graph, tree);
    Require(tree.derived_protocol == evaluation.derived_protocol,
            Error::kPlacement);
    if (tree.derived_protocol)
      Require(CheckDerivedNativeProtocol(graph, *tree.derived_protocol),
              Error::kPlacement);
    ScratchArray(placements_, graph.ops.size());
    // Class captures and original edge controls can escape separately.
    // Only group fixed columns retained for the same verification lifetime.
    flow_.expressions.resize(graph.ops.size());
    const auto first_control = exceptions ? exceptions->control.units.size() : graph.blocks.size();
    Require(first_control <= control.nodes.size(), Error::kControl);
    const auto synthetic_count = control.nodes.size() - first_control;
    PackColumns(ColumnSize{flow_.statements, graph.ops.size()},
                ColumnSize{flow_.buffered_properties, graph.ops.size()},
                ColumnSize{flow_.defined_properties, tree.properties.size()},
                ColumnSize{flow_.snapshots, graph.ops.size()},
                ColumnSize{flow_.receivers, graph.ops.size()},
                ColumnSize{flow_.branch_polarity, graph.ops.size()},
                ColumnSize{flow_.controls, synthetic_count},
                ColumnSize{flow_.control_statements, synthetic_count});
    flow_.definitions = OriginalDefinitions<ExprId>(tree.expressions.size());
    if (evaluation.cells) {
      flow_.cells.resize(evaluation.cells->cells.cells.size());
      flow_.cell_bindings.resize(evaluation.cells->cells.cells.size());
    }
    ScratchArray(assigned_, tree.symbols.size());
    ScratchArray(declared_, tree.symbols.size());
    ScratchArray(written_, tree.symbols.size());
    // Source parameter writes would invalidate an entry-bound SSA value.
    // One census covers all assignment/update occurrences, independent of CFG
    // layout. Rebinding cells is handled by their distinct storage as before.
    for (const auto& expression : tree.expressions) {
      if (const auto* assignment = std::get_if<AssignmentExpr>(&expression.expression))
        if (const auto* target = std::get_if<SymbolTarget>(&assignment->target))
          written_[target->symbol.value] = 1;
      if (const auto* update = std::get_if<UpdateExpr>(&expression.expression))
        written_[update->symbol.value] = 1;
    }
    ScratchArray(tasks_, control.nodes.size());
    ScratchArray(loops_, control.loops.size());
    if(control.forward_regions){ScratchArray(regions_,control.forward_regions->regions.size());ScratchArray(forward_prefixes_,graph.blocks.size());}
    if (exceptions) {
      flow_.catch_parameters.resize(graph.values.size());
      flow_.tries.resize(exceptions->regions.regions.size());
      std::size_t inactive = 0;
      for (const auto& r : exceptions->regions.layout.regions) { inactive += r.inactive.has_value(); }
      if (inactive || (exceptions->for_of && !exceptions->for_of->ownership.Forwarding().regions.empty())) {
        flow_.exception_regions.resize(exceptions->regions.layout.regions.size());
        for (std::size_t r=0;r<flow_.exception_regions.size();++r) {
          const auto& input=exceptions->regions.layout.regions[r];
          flow_.exception_regions[r]={input.body,input.handler};
        }
      }
      flow_.inactive_regions.resize(inactive);
      std::size_t index = 0;
      for (const auto& r : exceptions->regions.layout.regions) {
        if (r.inactive) flow_.inactive_regions[index++] = *r.inactive;
      }
    }
    flow_.edge_controls.resize(graph.edges.size());
    for(const auto& node:control.nodes) {
      if(!node.arms||!std::holds_alternative<std::monostate>(node.synthetic))continue;
      const auto predicate=DecisionPredicate(node);const auto& block=DecisionBlock(node);
      for(std::uint8_t i=0;i<block.edge_count;++i) {
        const analysis::EdgeId edge{block.first_edge.value+i};
        Require(edge.value<graph.edges.size()&&!flow_.edge_controls[edge.value],Error::kControl);
        flow_.edge_controls[edge.value]=predicate;
      }
    }
    ScratchArray(decision_branches_, graph.ops.size());
    for (const auto& node : control.nodes) {
      if (!node.decision) continue;
      const auto predicate = node.decision->predicate.value_or(node.decision->evaluate);
      decision_branches_[DecisionPredicate(control.nodes[predicate.value]).value] = 1;
    }
    flow_.first_control = {static_cast<std::uint32_t>(first_control)};
    if (exceptions && !exceptions->control.inactive_controls.empty()) {
      flow_.inactive_controls.resize(flow_.controls.size());
      for (const auto inactive : exceptions->control.inactive_controls) {
        Require(inactive.value >= flow_.first_control.value && inactive.value < control.nodes.size(), Error::kControl);
        flow_.inactive_controls[inactive.value - flow_.first_control.value] = 1;
      }
    }
    if (!control.forwarding.empty()) flow_.forwarded_controls.resize(flow_.controls.size());
    if(control.switches) {
      ScratchArray(switch_entries_,graph.blocks.size());ScratchArray(switch_tests_,graph.blocks.size());
      ScratchArray(switch_statements_,control.switches->regions.size()+control.switches->wrapper_count);flow_.switch_controls.resize(flow_.controls.size());
      for(std::uint32_t p=0;p<control.switches->ports.size();++p){const auto kind=control.switches->ports[p].kind;if(kind==SwitchPortKind::kMatch||kind==SwitchPortKind::kMiss)flow_.switch_controls[p]=1;}
      for(std::uint32_t r=0;r<control.switches->regions.size();++r){switch_entries_[control.switches->regions[r].entry.value]=r;}
      for(std::uint32_t c=0;c<control.switches->clauses.size();++c)if(const auto&t=control.switches->clauses[c].test){switch_tests_[t->block.value]=c;decision_branches_[t->branch.value]=1;}
    }
    if (evaluation.phis) {
      if (assembly) {
        logicals_ = assembly->Selections();
      } else {
        owned_logicals_ = FindSelectionExpressions(graph, control, evaluation, exceptions);
        logicals_ = owned_logicals_;
      }
      if (!logicals_.empty()) {
        ScratchArray(logical_branches_, graph.ops.size());
        flow_.conditional_operations.resize(graph.ops.size());
        flow_.branch_predicates.resize(graph.ops.size());
        ScratchArray(selection_tasks_, logicals_.size());
        ScratchArray(original_prefixes_, graph.ops.size());
        for (std::size_t i = 0; i < logicals_.size(); ++i) {
          logical_branches_[logicals_[i].branch.value] = i;
          if (logicals_[i].HasSharedInputs()) for (const auto& condition : logicals_[i].conditions) {
            if (condition.shared_input) decision_branches_[condition.branch.value] = 1;
          }
          if (logicals_[i].original_prefix) for (const auto prefix : *logicals_[i].original_prefix) {
            Require(!original_prefixes_[prefix.value], Error::kPlacement); original_prefixes_[prefix.value] = 1;
          }
          for (const auto& prefix : logicals_[i].original_condition_prefixes) {
            Require(!original_prefixes_[prefix.operation.value], Error::kPlacement); original_prefixes_[prefix.operation.value] = 1;
          }
          for (const auto effect : logicals_[i].arm_effects) {
            Require(!original_prefixes_[effect.value], Error::kPlacement); original_prefixes_[effect.value] = 1;
          }
        }
      }
    }
    Require(!evaluation.result_saved || (exceptions_ && exceptions_->result_stages), Error::kSnapshot);
    if (exceptions_ && exceptions_->result_stages) {
      try {
        flow_.result_stages = IndexExceptionResultStages(graph, evaluation,
            exceptions_->result_stages->entry, exceptions_->result_stages->stages);
      } catch (TreeStructureError error) {
        if (error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
        if (error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
        throw Error::kSnapshot;
      }
    }
    for (const auto symbol : sequences.Symbols()) {
      Require(!declared_[symbol.value], Error::kPlacement);
      declared_[symbol.value] = 1;
      assigned_[symbol.value] = tree.symbols[symbol.value].kind != BindingKind::kCatchParameter;
    }
  }
  TreeFlow Run(ForOfEmissionView* prepared_iteration, ForInEmissionView* prepared_enumeration) {
    const bool has_carried = evaluation_.cells && std::any_of(
        evaluation_.cells->cells.renewals.begin(), evaluation_.cells->cells.renewals.end(),
        [](const auto& row) { return std::holds_alternative<CarriedCellBinding>(row.binding); });
    if (evaluation_.cells && !evaluation_.cells->deferred.empty()) {
      // Recheck successful Commit dominance on the actual normal/exception
      // graph. Native declaration scope is an additional independent proof.
      Require(VerifyDeferredCells(graph_, *evaluation_.cells), Error::kEvaluation);
    }
    if(evaluation_.for_of) {
      Require(exceptions_ && exceptions_->for_of,Error::kControl);
      if (prepared_iteration) {
        iteration_.emplace(std::move(*prepared_iteration));
      } else {
        auto view = BuildForOfEmissionView(graph_, *exceptions_->for_of, *evaluation_.for_of, &evaluation_);
        if (const auto* f = std::get_if<ForOfIterationFailure>(&view)) {
          if (f->kind == ForOfIterationError::kResourceLimit) throw Error::kResourceLimit;
          if (f->kind == ForOfIterationError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kControl;
        }
        iteration_.emplace(std::get<ForOfEmissionView>(std::move(view)));
        iteration_->BindSelectionGuards(graph_, evaluation_, logicals_);
      }
      ScratchArray(iteration_statements_,iteration_->loops.size());ScratchArray(iteration_scopes_,iteration_->loops.size());
      flow_.for_of.emplace();flow_.for_of->statements.resize(iteration_->loops.size());flow_.for_of->closes.resize(iteration_->closes.size());
      flow_.for_of->retained_close_sites.resize(iteration_->retained_close_count);
      flow_.for_of->controls.resize(flow_.controls.size());
      flow_.for_of->exhaustion_scopes.resize(iteration_->loops.size());
      flow_.for_of->break_scopes.resize(iteration_->exit_copies.routes.size());
      flow_.for_of->exit_skips.resize(iteration_->exit_copies.routes.size());
    }
    if (evaluation_.cells && (!evaluation_.cells->deferred.empty() || has_carried)) {
      Require(evaluation_.cells->environments != nullptr, Error::kEvaluation);
      auto scopes = exceptions_ ? BuildPhasedCellLifetimes(graph_, *evaluation_.cells->environments,
          evaluation_.cells->cells, *exceptions_, evaluation_.for_of ? &*evaluation_.for_of : nullptr,
          iteration_ ? &*iteration_ : nullptr,
          evaluation_.cells->deferred)
          : BuildCellLifetimes(graph_, *evaluation_.cells->environments, evaluation_.cells->cells,
              control_, evaluation_.cells->deferred);
      if (const auto* error = std::get_if<CellLifetimeError>(&scopes)) {
        if (*error == CellLifetimeError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == CellLifetimeError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kPlacement;
      }
      deferred_scopes_.emplace(std::get<CellLifetimes>(std::move(scopes)));
      ScratchArray(deferred_scope_blocks_, deferred_scopes_->scopes.size());
      if (has_carried) {
        Require(exceptions_, Error::kControl);
        const auto& plan = *evaluation_.cells;
        auto scheduled = BuildCarriedLifetimes(graph_, *plan.environments, plan.cells,
            *deferred_scopes_, *exceptions_, plan.identities.canonical);
        if (const auto* error = std::get_if<CarryPlacementFailure>(&scheduled)) {
          if (error->kind == CarryPlacementError::kResourceLimit) throw Error::kResourceLimit;
          if (error->kind == CarryPlacementError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kPlacement;
        }
        carried_.emplace(std::get<CarriedLifetimes>(std::move(scheduled)));
        ScratchArray(carry_pending_, carried_->cells.size());
        flow_.carried_declarations.resize(carried_->loop_cells.size());
        flow_.carried_seeds.resize(carried_->seed_cells.size());
        ScratchArray(carry_pending_uses_, tree_.expressions.size());
      }
    }
    if (evaluation_.for_in) {
      Require(exceptions_, Error::kControl);
      if (prepared_enumeration) {
        enumeration_.emplace(std::move(*prepared_enumeration));
      } else {
        auto view = BuildForInEmissionView(graph_, exceptions_->regions, exceptions_->control,
            *evaluation_.for_in, *evaluation_.for_in_events,
            iteration_ ? &iteration_->forwarding : nullptr, &evaluation_);
        if (const auto* failure = std::get_if<ForInFailure>(&view)) {
          if (failure->kind == ForInError::kResourceLimit) throw Error::kResourceLimit;
          if (failure->kind == ForInError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kControl;
        }
        enumeration_.emplace(std::get<ForInEmissionView>(std::move(view)));
        const auto copies = VerifyForInCopyState(graph_, evaluation_, *enumeration_);
        if (const auto* failure = std::get_if<ForInFailure>(&copies)) {
          if (failure->kind == ForInError::kResourceLimit) throw Error::kResourceLimit;
          if (failure->kind == ForInError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kControl;
        }
      }
      ScratchArray(enumeration_statements_, enumeration_->loops.size());
      ScratchArray(enumeration_scopes_, enumeration_->loops.size());
      flow_.enumerations.resize(enumeration_->loops.size());
      flow_.enumeration_controls.resize(flow_.controls.size());
      AccountForwardedHandlerControls();
    }
    edges_.emplace(graph_, evaluation_, tree_, flow_, declared_, assigned_, sequences_,
        iteration_ ? &*iteration_ : nullptr, enumeration_ ? &*enumeration_ : nullptr);
    IndexPlacements();
    edges_->IndexResults();
    ModulePairs();
    CheckBodyOrigin();
    CapturedCells();
    ModuleAliases();
    auto first_child = Declarations();
    edges_->BindResults();
    SavedSelections();
    // A predicate save can contain an already verified exception prefix.
    // Index those original copies before matching the save to its value.
    edges_->EmbeddedStages([this](analysis::OpId operation, ExprId expression) {
      RootExpression(operation, expression);
    });
    PredicateSnapshots();
    edges_->ConsumeInvocationSaves(sequences_.Block(tree_.body), first_child);
    edges_->Consume(analysis::MethodEntryKey{},
        sequences_.Block(tree_.body), first_child);
    std::size_t pending = 1;
    std::size_t retained_closes = 0;
    tasks_[0] = {control_.entry, tree_.body, first_child};
    while (pending != 0) {
      auto region = tasks_[--pending];
      const auto& block = sequences_.Block(region.block);
      auto child = region.first_child;
      std::optional<ControlId> cursor = region.entry;
      bool suspended = false;
      while (cursor && cursor != region.stop) {
        const auto& node = control_.nodes[cursor->value];
        const auto following = enumeration_ && enumeration_->continuations[cursor->value] ?
            enumeration_->continuations[cursor->value]->next : node.next;
        if (exceptions_ && std::holds_alternative<std::monostate>(node.synthetic)) {
          const auto& unit = exceptions_->control.units[cursor->value];
          if(const auto* close=std::get_if<ProtocolCloseUnit>(&unit)) {
            Require(iteration_ && iteration_->closes[cursor->value],Error::kControl);
            const auto& stages = iteration_->close_stages;
            if (!stages.transfers.empty() && stages.transfers[cursor->value])
              edges_->StageClose(*cursor, block, child);
            if (close->continuation == CloseContinuationPlacement::kRequiresFinalizer) {
              auto& sites = flow_.for_of->retained_close_sites;
              Require(retained_closes < sites.size(), Error::kControl);
              sites[retained_closes++] = {*cursor, {region.block, child}};
            }
            if(close->pending.kind==analysis::PendingCompletionKind::kReturn || close->pending.kind==analysis::PendingCompletionKind::kThrow) {
              Require(child<block.child_count,Error::kSequence);const auto statement=sequences_.Child(block.first_child+child++);
              const auto& syntax=tree_.statements[statement.value].statement;
              std::optional<ExprId> value;
              if(close->pending.kind==analysis::PendingCompletionKind::kReturn){const auto* returned=std::get_if<ReturnStmt>(&syntax);Require(returned,Error::kPlacement);value=returned->value;}
              else {const auto* thrown=std::get_if<ThrowStmt>(&syntax);Require(thrown,Error::kPlacement);value=thrown->value;}
              const auto& completion = *iteration_->closes[cursor->value];
              Require(value && completion.payload, Error::kPlacement);
              // The current control arm can precede another arm that supplies
              // the same Phi. Seal payloads after witnessing all edge copies.
              auto witness = location_;
              witness.control = *cursor;
              witness.edge = completion.edge;
              witness.expression = *value;
              witness.statement = statement;
              iteration_payloads_.push_back({*completion.payload, *value, witness});
              flow_.for_of->closes[cursor->value]=statement;
            }
            if (iteration_->closes[cursor->value]->transfer == cursor) {
              Require(close->pending.kind == analysis::PendingCompletionKind::kBreak, Error::kPlacement);
              Require(child < block.child_count, Error::kSequence);
              const auto statement = sequences_.Child(block.first_child + child++);
              const auto* jump = std::get_if<BreakStmt>(&tree_.statements[statement.value].statement);
              const auto* origin = std::get_if<EdgeOrigin>(&tree_.origins[tree_.statements[statement.value].origin.value]);
              Require(jump && jump->target == IterationBreakTarget(close->protocol.value, *cursor) &&
                  origin && origin->edge == iteration_->closes[cursor->value]->edge, Error::kPlacement);
              flow_.for_of->closes[cursor->value] = statement;
            }
            cursor=node.next;continue;
          }
          if (const auto* region = std::get_if<TryControlUnit>(&unit)) {
            if (enumeration_ && enumeration_->forwarded_regions[region->region.value]) {
              cursor = following; continue;
            }
            Try(region->region, block, child, pending);
            cursor = node.next;
            continue;
          }
          if (std::holds_alternative<TryExitUnit>(unit)) {
            cursor = following;
            continue;
          }
          const auto original = std::get<PhaseControlUnit>(unit).block;
          Require(SourceBlock(node) == original, Error::kControl);
          if (graph_.phases[original.value].phase == analysis::ExceptionPhase::kCatch)
            edges_->Catch(original, block, child);
        }
        if (const auto* port = std::get_if<ControlForward>(&node.synthetic)) {
          Require(!exceptions_ && cursor->value >= flow_.first_control.value, Error::kControl);
          flow_.forwarded_controls[cursor->value - flow_.first_control.value] = *port;
          cursor = node.next; continue;
        }
        if(const auto* port=std::get_if<SwitchPort>(&node.synthetic)) {
          Require(control_.switches && port->port<control_.switches->ports.size(),Error::kControl);
          const auto& evidence=control_.switches->ports[port->port];
          Require(evidence.edge.value < graph_.edges.size() &&
                  graph_.edges[evidence.edge.value].source == node.block &&
                  evidence.region < control_.switches->regions.size(),Error::kControl);
          const auto offset=cursor->value-flow_.first_control.value;
          const bool edge_in_body = evidence.kind == SwitchPortKind::kMatchBreak ||
                                    evidence.kind == SwitchPortKind::kMissBreak;
          const bool entry_break = edge_in_body || evidence.kind == SwitchPortKind::kGroupBreak;
          if (edge_in_body) edges_->Consume(evidence.edge, block, child);
          if(evidence.kind==SwitchPortKind::kBreak || entry_break) {
            const auto slot = control_.switches->BreakSlot(evidence.region,graph_.edges[evidence.edge.value].target);
            Require(slot && *slot < switch_statements_.size() && switch_statements_[*slot] &&
                    child < block.child_count,Error::kSequence);
            const auto statement=sequences_.Child(block.first_child+child++);
            const auto* jump=std::get_if<BreakStmt>(&tree_.statements[statement.value].statement);
            const auto origin=tree_.statements[statement.value].origin;
            Require(jump && jump->target==*switch_statements_[*slot] && origin.value<tree_.origins.size(),Error::kPlacement);
            const auto* edge=std::get_if<EdgeOrigin>(&tree_.origins[origin.value]);Require(edge && edge->edge==evidence.edge,Error::kPlacement);
            flow_.controls[offset]=origin;flow_.control_statements[offset]=statement;
          } else {
            Require(evidence.kind == SwitchPortKind::kFallThrough,Error::kControl);
            const auto& proof = *control_.switches;
            const auto& arc = graph_.edges[evidence.edge.value];
            const auto& owner = proof.blocks[arc.source.value];
            Require(owner && owner->region == evidence.region && !owner->Dispatch() &&
                    evidence.clause == owner->clause.value_or(SwitchPortEvidence::kNoClause),Error::kControl);
            const auto& group = proof.regions[evidence.region];
            if (owner->tail) {
              const auto next = *owner->tail + 1;
              Require(next <= group.tails.size() &&
                      (next == group.tails.size() ? group.follow : group.tails[next]) == arc.target,
                      Error::kControl);
            } else {
              // Replay the lexical successor independently. An empty
              // group starts at its first key, not its owning body.
              const auto next = *owner->clause + 1;
              const auto end = group.first_clause + group.clause_count;
              Require(next > group.first_clause && next <= end,Error::kControl);
              if (next == end) {
                // The actual clause list also sees a synthesized default
                // carrying edge copies. Never fall through into it.
                const auto statement = switch_statements_[evidence.region];
                Require(statement && !group.miss_break,Error::kControl);
                const auto* syntax = std::get_if<SwitchStmt>(&tree_.statements[statement->value].statement);
                Require(syntax && sequences_.Block(syntax->body).child_count == group.clause_count &&
                        (group.tails.empty() ? group.follow : group.tails.front()) == arc.target,
                        Error::kControl);
              } else {
                const auto& clause = proof.clauses[next];
                Require(!clause.entry_break &&
                        (clause.test ? graph_.edges[clause.test->match.value].target : clause.body) == arc.target,
                        Error::kControl);
              }
            }
            flow_.switch_controls[offset] = 1;
          }
          cursor=entry_break ? std::nullopt : node.next;continue;
        }
        if(std::holds_alternative<RegionControl>(node.synthetic) || std::holds_alternative<RegionTransfer>(node.synthetic)) {
          suspended = Region(*cursor, region, following, child, pending);
          if (suspended) break;
          cursor=following;continue;
        }
        if (!std::holds_alternative<std::monostate>(node.synthetic)) {
          if(const auto* scope=std::get_if<IteratorScopeControl>(&node.synthetic)) {
            const auto i=scope->protocol.value;Require(iteration_ && iteration_->single_pass && i<iteration_statements_.size() && iteration_statements_[i],Error::kControl);
            IterationLoop(i,*cursor,iteration_->loops[i].header,block,child,pending);
            cursor=node.next;continue;
          }
          if(iteration_)if(const auto* wrapper=std::get_if<LoopControl>(&node.synthetic);wrapper && iteration_->wrappers[wrapper->loop.value]) {
            const auto i=*iteration_->wrappers[wrapper->loop.value];Require(iteration_statements_[i] && loops_[wrapper->loop.value],Error::kControl);
            IterationLoop(i,*cursor,control_.loops[wrapper->loop.value].body,block,child,pending);
            cursor=node.next;continue;
          }
          if (enumeration_) if (const auto* wrapper = std::get_if<LoopControl>(&node.synthetic);
              wrapper && enumeration_->wrappers[wrapper->loop.value]) {
            const auto i = *enumeration_->wrappers[wrapper->loop.value];
            Require(enumeration_statements_[i].has_value() && loops_[wrapper->loop.value].has_value(), Error::kControl);
            const auto statement = *enumeration_statements_[i];
            EnumerationLoop(i, block, child, pending, control_.loops[wrapper->loop.value].body);
            const auto offset = cursor->value - flow_.first_control.value;
            flow_.enumeration_controls[offset] = EnumerationControl::kLoop;
            flow_.controls[offset] = tree_.statements[statement.value].origin; flow_.control_statements[offset] = statement;
            cursor = node.next; continue;
          }
          Loop(*cursor, block, child, pending);
          cursor = node.next;
          continue;
        }
        const auto& source = graph_.blocks[SourceBlock(node).value];
        // Branch operations live at Before, but their successors live at Commit.
        // Only a checked empty boundary permits the predicate at Commit; no
        // normal-copy writes or effects may intervene in that relocation.
        std::optional<analysis::OpId> predicate;
        if (exceptions_) {
          const auto& phase = graph_.phases[SourceBlock(node).value];
          if (phase.phase == analysis::ExceptionPhase::kCommit && phase.operation &&
              analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[phase.operation->value].operation))
            predicate = phase.operation;
        }
        bool switched=false;std::optional<ControlId> switch_follow;
        const auto count = predicate ? 1U : source.op_count;
        const auto first=exceptions_ || forward_prefixes_.empty()?0:forward_prefixes_[node.block.value].value_or(0);
        Operations(cursor,region,node,source,predicate,first,count,child,pending,switched,switch_follow);
        if(switched){cursor=switch_follow;continue;}
        if (!node.arms) NormalEdges(source, block, child);
        if(iteration_ && predicate) {
          if (const auto* route = YieldReturnBranch(evaluation_, *predicate)) {
            std::uint32_t empty = 0;
            const auto consume = [&](analysis::EdgeId edge) {
              if (!iteration_->exit_copies.Suppresses(edge)) edges_->Consume(edge, BlockStmt{}, empty);
            };
            consume(route->returned);
            for (const auto& step : route->preparations) {
              consume(step.commit);
              consume(step.successor);
            }
            edges_->Consume(route->next, block, child);
            cursor = route->continuation; continue;
          }
          const auto member=evaluation_.for_of->operations[predicate->value];
          if (member && member->role == ForOfRole::kDecision) {
            const auto& loop = iteration_->loops[member->protocol.value];
            RecordNativeExhaustion(node, loop.exhausted, flow_.for_of->controls);
            cursor = loop.body;
            continue;
          }
        }
        if (enumeration_ && predicate) {
          const auto member = evaluation_.for_in->operations[predicate->value];
          if (member && member->role == ForInRole::kDecision) {
            const auto& placement = enumeration_->loops[member->loop];
            if (placement.loop) {
              RecordNativeExhaustion(node, evaluation_.for_in->loops[member->loop].done_edge,
                  flow_.enumeration_controls);
              cursor = placement.body;
            } else {
              EnumerationLoop(member->loop, block, child, pending, placement.body);
              cursor = following;
            }
            continue;
          }
        }
        cursor = following;
      }
      if (suspended) continue;
      Require(!region.stop || cursor == region.stop, Error::kControl);
      Require(child == region.end_child.value_or(block.child_count), Error::kSequence);
    }
    if (enumeration_) edges_->Forwarded(*enumeration_);
    if(iteration_)edges_->ProtocolOwned(*iteration_);
    edges_->Finish();
    for (const auto& check : iteration_payloads_) {
      LocationScope location(*this, check.location);
      VerifyIterationPayload(check.expected, check.expression);
    }
    if (iteration_) {
      Require(retained_closes == flow_.for_of->retained_close_sites.size(), Error::kControl);
      VerifyIterationInputs();
      BindCloseTransfers();
    }
    CarriedTransports();
    if (carried_) {
      if (flow_.carried_accesses.empty()) flow_.carried_accesses = std::move(carried_->operations);
      else for (std::size_t i = 0; i < carried_->operations.size(); ++i) {
        if (!carried_->operations[i]) continue;
        Require(!flow_.carried_accesses[i], Error::kPlacement);
        flow_.carried_accesses[i] = carried_->operations[i];
      }
    }
    Arrays();
    Objects();
    ArgumentSnapshots();
    ExpressionScopes();
    NumericUpdates();
    PrivateBindingUses(TemporaryReason::kEnvironmentCarry, carry_pending_uses_);
    PrivateBindingUses(TemporaryReason::kFieldSnapshot, flow_.field_snapshot_uses);
    Require(next_carry_declaration_ == flow_.carried_declarations.size() &&
        next_carry_seed_ == flow_.carried_seeds.size(), Error::kPlacement);
    std::sort(flow_.carried_declarations.begin(), flow_.carried_declarations.end(),
        [&](const auto& a, const auto& b) { return a.cell < b.cell; });
    for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
      const auto& symbol = tree_.symbols[i];
      if (symbol.kind == BindingKind::kParameter || symbol.kind == BindingKind::kFunctionSelf) {
        Require(!declared_[i] && !assigned_[i], Error::kSnapshot);
      } else if (symbol.kind == BindingKind::kLocal ||
                 symbol.kind == BindingKind::kCapture ||
                 symbol.kind == BindingKind::kClassInner ||
                 symbol.kind == BindingKind::kModule ||
                 symbol.kind == BindingKind::kCatchParameter) {
        Require(declared_[i] && !assigned_[i], Error::kSnapshot);
      } else
        Require(declared_[i] && assigned_[i], Error::kSnapshot);
    }
    for (const auto cell : flow_.cells) { Require(cell.has_value(), Error::kPlacement); }
    if (exceptions_) {
      for (std::size_t i = 0; i < graph_.values.size(); ++i) {
        const auto& value = graph_.values[i];
        Require(flow_.catch_parameters[i].has_value() ==
            (value.life == analysis::ValueLife::kLive &&
             std::holds_alternative<analysis::CatchDefinition>(value.origin) &&
             (!enumeration_ || !enumeration_->forwarded_blocks[std::get<analysis::CatchDefinition>(value.origin).block.value]) &&
             (!iteration_ || (!iteration_->close_blocks[std::get<analysis::CatchDefinition>(value.origin).block.value] && (iteration_->forwarding.blocks.empty() || !iteration_->forwarding.blocks[std::get<analysis::CatchDefinition>(value.origin).block.value])))), Error::kPlacement);
      }
      for (std::size_t i = 0; i < flow_.tries.size(); ++i) {
        Require(flow_.tries[i].has_value() == (!exceptions_->regions.layout.regions[i].inactive &&
            (!enumeration_ || !enumeration_->forwarded_regions[i]) &&
            (!iteration_ || (exceptions_->control.region_roles[i]!=ExceptionRegionRole::kProtocolOwned && exceptions_->control.region_roles[i]!=ExceptionRegionRole::kForwardedTry))), Error::kControl);
      }
    }
    Require(pending_guards_ == 0, Error::kPlacement);
    VerifyConcurrentTree(graph_,evaluation_,tree_,flow_);
    sequences_.Finish(graph_, evaluation_, iteration_ ? &*iteration_ : nullptr, flow_);
    flow_.value_revision = graph_.revision;
    flow_.cfg_revision = graph_.cfg_revision;
    if (enumeration_) {
      edges_.reset();
      flow_.forwarded_operations = std::move(enumeration_->forwarded_operations);
      flow_.forwarded_blocks = std::move(enumeration_->forwarded_blocks);
      flow_.forwarded_stages = std::move(enumeration_->stages);
      flow_.enumeration_copy_placements = std::move(enumeration_->copies);
      flow_.enumeration_steps = std::move(enumeration_->step_stages);
      enumeration_.reset();
    }
    if(iteration_)flow_.for_of->view=std::move(*iteration_);
    // The returned flow retains verified placements only. Credit selection
    // storage here only when the checker derived and owned it.
    return std::move(flow_);
  }

 private:
  void BindCloseTransfers() {
    const auto labelled_exit = [&](const ForOfEmissionClose& close) -> const RegionTransfer* {
      return close.transfer ? std::get_if<RegionTransfer>(&control_.nodes[close.transfer->value].synthetic) : nullptr;
    };
    const auto direct = [&](const ForOfEmissionClose& close) {
      // A staged transfer targets the copy scope first. IterationLoop checks
      // its original enclosing-loop jump after those copies have run.
      return close.transfer && (close.enclosing_transfer || labelled_exit(close)) &&
          !iteration_->exit_copies.Transfer(*close.transfer);
    };
    std::size_t count=0;
    for(const auto& close:iteration_->closes.Rows()){count+=direct(close);}
    flow_.for_of->enclosing_transfers.resize(count);
    std::size_t next=0;
    for(std::uint32_t index=0;index<iteration_->closes.size();++index) {
      const auto& close=iteration_->closes[index];
      if(!close || !close->transfer)continue;
      // The staged continuation is checked and placed by IterationLoop. Its
      // initial source statement leaves the copy scope before the final jump.
      if (close->enclosing_transfer && close->enclosing_transfer->kind == LoopTransferKind::kContinue &&
          iteration_->loops[close->protocol.value].lowering == ForOfLowering::kLanguage && !direct(*close))
        continue;
      auto& statement=flow_.for_of->closes[index];
      if(close->transfer->value!=index) {
        const auto first=flow_.first_control.value;
        Require(close->transfer->value>=first,Error::kPlacement);
        const auto offset=close->transfer->value-first;
        Require(offset<flow_.control_statements.size(),Error::kPlacement);
        const auto placed=flow_.control_statements[offset];
        Require(placed.value<tree_.statements.size() &&
            tree_.statements[placed.value].origin==flow_.controls[offset],Error::kPlacement);
        Require(!statement || statement==placed,Error::kPlacement);
        statement=placed;
      }
      Require(statement && statement->value<tree_.statements.size(),Error::kPlacement);
      const auto& syntax=tree_.statements[statement->value].statement;
      // A staged jump first exits the verified copy scope. IterationLoop
      // validates its continuation after all edge assignments.
      if (const auto route = iteration_->exit_copies.Transfer(*close->transfer)) {
        const auto* jump = std::get_if<BreakStmt>(&syntax);
        Require(jump && *route < flow_.for_of->break_scopes.size() &&
            jump->target == flow_.for_of->break_scopes[*route], Error::kPlacement);
        continue;
      }
      Require(close->ResumeKind() == analysis::PendingCompletionKind::kBreak
          ? std::holds_alternative<BreakStmt>(syntax)
          : std::holds_alternative<ContinueStmt>(syntax),Error::kPlacement);
      if (direct(*close)) {
        const auto kind = close->enclosing_transfer ? close->enclosing_transfer->kind : LoopTransferKind::kBreak;
        const auto target = [&] {
          if (const auto* label = labelled_exit(*close)) {
            Require(label->scope.value < regions_.size() && regions_[label->scope.value], Error::kPlacement);
            return *regions_[label->scope.value];
          }
          const auto owner = close->enclosing_transfer->loop;
          Require(owner.value < loops_.size() && loops_[owner.value], Error::kPlacement);
          return kind == LoopTransferKind::kBreak ? LoopBreakTarget(owner, *loops_[owner.value]) : *loops_[owner.value];
        }();
        if (kind == LoopTransferKind::kBreak) {
          const auto* jump = std::get_if<BreakStmt>(&syntax);
          Require(jump && jump->target == target, Error::kPlacement);
        } else {
          const auto* jump = std::get_if<ContinueStmt>(&syntax);
          Require(jump && jump->target == target, Error::kPlacement);
        }
        flow_.for_of->enclosing_transfers[next++]={{index},*statement,target,tree_.statements[statement->value].origin,kind};
      }
    }
  }
  void Switch(std::uint32_t index, StmtId parent, std::uint32_t& child,
              std::size_t& pending) {
    const auto& proof = *control_.switches;
    const auto& region = proof.regions[index];
    const auto& outer = sequences_.Block(parent);
    Require(child < outer.child_count && !switch_statements_[index],
            Error::kSequence);
    if (region.miss_break) {
      Require(region.miss_break->port < proof.ports.size(),Error::kControl);
      const auto& miss = proof.ports[region.miss_break->port];
      Require(miss.region == index && miss.kind == SwitchPortKind::kMissBreak &&
              !region.tails.empty(),Error::kControl);
    }
    auto statement = sequences_.Child(outer.first_child + child++);
    auto enclosing = outer.scope;
    for (auto i = region.tails.size(); i-- > 0;) {
      const auto& wrapper = sequences_.Block(statement);
      Require(wrapper.child_count && tree_.scopes[wrapper.scope.value].parent == enclosing,
              Error::kPlacement);
      const auto slot = proof.WrapperSlot(index,i);
      const auto tail = region.tails[i];
      Require(tail.value < proof.blocks.size() && proof.blocks[tail.value] &&
              proof.blocks[tail.value]->region == index && proof.blocks[tail.value]->tail == i &&
              slot < switch_statements_.size() && !switch_statements_[slot],Error::kControl);
      switch_statements_[slot] = statement;
      Require(pending < tasks_.size(),Error::kResourceLimit);
      tasks_[pending++] = {SwitchBodyEntry(control_,region.tails[i]),statement,1};
      const auto inner = sequences_.Child(wrapper.first_child);
      Require(tree_.statements[inner.value].origin == tree_.statements[statement.value].origin,
              Error::kPlacement);
      statement = inner;
      enclosing = wrapper.scope;
    }
    const auto* syntax =
        std::get_if<SwitchStmt>(&tree_.statements[statement.value].statement);
    Require(syntax, Error::kPlacement);
    const auto& clauses = sequences_.Block(syntax->body);
    Require(clauses.child_count >= region.clause_count, Error::kSequence);
    if (!region.tails.empty())
      Require(tree_.scopes[clauses.scope.value].parent == enclosing,Error::kPlacement);
    std::optional<analysis::EdgeId> default_exit;
    // Check the emitted order independently of the planner's reverse
    // layout pass. Empty labels must all reach the same physical body.
    std::optional<analysis::WorkBlockId> pending_match, default_body;
    switch_statements_[index] = statement;
    for (std::uint32_t c = 0; c < region.clause_count; ++c) {
      const auto& expected = proof.clauses[region.first_clause + c];
      const auto id = sequences_.Child(clauses.first_child + c);
      const auto* clause =
          std::get_if<SwitchCaseStmt>(&tree_.statements[id.value].statement);
      Require(
          clause && clause->condition.has_value() == expected.test.has_value(),
          Error::kPlacement);
      const auto& body = sequences_.Block(clause->body);
      Require(tree_.scopes[body.scope.value].parent == clauses.scope,
              Error::kPlacement);
      if (expected.test) {
        const auto& t = *expected.test;
        Require(t.discriminant_on_left == clause->discriminant_on_left &&
                    (t.discriminant_on_left || syntax->predicate_cases),
                Error::kControl);
        const auto target = graph_.edges[t.match.value].target;
        const bool grouped = expected.entry_break && pending_match;
        if (expected.entry_break) {
          Require((!pending_match || *pending_match == target) && !expected.body && proof.BreakSlot(index,target) &&
                  expected.entry_break->port < proof.ports.size(),Error::kControl);
          const auto& port = proof.ports[expected.entry_break->port];
          Require(port.region == index && port.clause == region.first_clause+c &&
                  port.edge == t.match &&
                  port.kind == (grouped ? SwitchPortKind::kGroupBreak : SwitchPortKind::kMatchBreak),
                  Error::kControl);
          pending_match.reset();
        } else {
          Require(!pending_match || *pending_match == target, Error::kControl);
          pending_match = target;
        }
        const auto* placed = std::get_if<ExprId>(
            &tree_.operations[*placements_[t.branch.value]].node);
        Require(placed && *placed == *clause->condition, Error::kPlacement);
        flow_.expressions[t.branch.value] = *clause->condition;
        flow_.branch_polarity[t.branch.value] =
            t.match == graph_.blocks[t.block.value].first_edge
                ? BranchPolarity::kTaken
                : BranchPolarity::kFallthrough;
        // A shared break is reachable without evaluating its own key.
        // Only an exclusive exit may execute its copies in the body.
        std::uint32_t empty = 0;
        const bool predicate_edge = !expected.entry_break || grouped;
        const bool match_in_test = predicate_edge && edges_->HasCopies(t.match);
        const bool miss_copies = edges_->HasCopies(t.miss);
        const bool miss_in_default = miss_copies &&
            (region.follow == graph_.edges[t.miss.value].target ||
             (region.miss_break && proof.ports[region.miss_break->port].edge == t.miss));
        Require(clause->matched.has_value() == match_in_test &&
                    clause->missed.has_value() == (!miss_in_default && miss_copies),
                Error::kPlacement);
        if (clause->matched) edges_->Decision(t.match, *clause->matched, true);
        else if (predicate_edge) edges_->Consume(t.match, BlockStmt{}, empty);
        if (miss_in_default)
          default_exit = t.miss;
        else if (clause->missed) edges_->Decision(t.miss, *clause->missed, false);
        else if (!region.miss_break || proof.ports[region.miss_break->port].edge != t.miss)
          edges_->Consume(t.miss, BlockStmt{}, empty);
        const auto& cmp = SwitchComparison(tree_, *clause);
        (void)cmp;
      } else {
        Require(!clause->matched && !clause->missed && clause->discriminant_on_left,
                Error::kPlacement);
        Require(!default_body && expected.body && !expected.entry_break,
                Error::kControl);
        default_body = expected.body;
      }
      if (expected.body) {
        Require(!pending_match || pending_match == expected.body, Error::kControl);
        pending_match.reset();
      }
      if (const auto entry = SwitchClauseEntry(control_, expected, graph_.blocks.size())) {
        Require(pending < tasks_.size(), Error::kResourceLimit);
        tasks_[pending++] = {*entry, clause->body, 0};
      } else
        Require(body.child_count == 0, Error::kSequence);
    }
    Require(!pending_match && !(default_body && default_exit), Error::kControl);
    auto at = region.entry;
    auto cursor = region.first_clause;
    const auto end = cursor + region.clause_count;
    while (true) {
      const auto& block = graph_.blocks[at.value];
      const auto test = switch_tests_[at.value];
      if (cursor < end && !proof.clauses[cursor].test) ++cursor;
      if (test) {
        Require(cursor < end && *test == cursor, Error::kControl);
        ++cursor;
      }
      if (at != region.entry)
        for (std::uint32_t o = 0; o < block.op_count; ++o) {
          const analysis::OpId op{block.first_op.value + o};
          if (test && proof.clauses[*test].test->branch == op) continue;
          DecisionOperation(op, parent, child - 1);
        }
      if (!test && (!region.miss_break ||
          proof.ports[region.miss_break->port].edge != block.first_edge)) {
        std::uint32_t empty = 0;
        edges_->Consume(block.first_edge, BlockStmt{}, empty);
      }
      const auto edge =
          test ? proof.clauses[*test].test->miss : block.first_edge;
      const auto next = graph_.edges[edge.value].target;
      if (!proof.blocks[next.value] ||
          proof.blocks[next.value]->region != index ||
          !proof.blocks[next.value]->Dispatch()) {
        if (cursor < end && !proof.clauses[cursor].test) ++cursor;
        Require(cursor == end,Error::kControl);
        if (region.miss_break) {
          const auto slot = proof.BreakSlot(index,next);
          Require(!default_body && slot && *slot != index &&
                  proof.ports[region.miss_break->port].edge == edge,Error::kControl);
        } else {
          const auto natural = region.tails.empty() ? region.follow : region.tails.front();
          Require((default_body ? default_body : natural) == next,Error::kControl);
        }
        break;
      }
      at = next;
    }
    // Matched arms still terminate or fall through only to their proved
    // successor case. The optional last clause owns the sole direct miss.
    Require(clauses.child_count == region.clause_count + (default_exit || region.miss_break),
        Error::kSequence);
    if (default_exit || region.miss_break) {
      const auto id = sequences_.Child(clauses.first_child + region.clause_count);
      const auto& statement = tree_.statements[id.value];
      const auto* clause = std::get_if<SwitchCaseStmt>(&statement.statement);
      Require(clause && !clause->condition && clause->discriminant_on_left &&
              !clause->matched && !clause->missed &&
              statement.origin == tree_.statements[syntax->body.value].origin, Error::kPlacement);
      const auto& body = sequences_.Block(clause->body);
      Require(tree_.scopes[body.scope.value].parent == clauses.scope &&
              tree_.statements[clause->body.value].origin == statement.origin, Error::kPlacement);
      if (region.miss_break) {
        const auto port = region.miss_break->port;
        Require(!default_body && (!default_exit || proof.ports[port].edge == *default_exit),
                Error::kControl);
        Require(pending < tasks_.size(), Error::kResourceLimit);
        tasks_[pending++] = {ControlId{static_cast<std::uint32_t>(graph_.blocks.size()+port)},clause->body,0};
      } else {
        std::uint32_t offset = 0;
        edges_->Consume(*default_exit, body, offset);
        Require(offset == body.child_count, Error::kSequence);
      }
    }
  }
  analysis::WorkBlockId SourceBlock(const ControlNode& node) const {
    if(!exceptions_ || !evaluation_.for_of)return node.block;
    const auto index=static_cast<std::size_t>(&node-control_.nodes.data());
    Require(index<exceptions_->control.units.size(),Error::kControl);
    const auto* phase=std::get_if<PhaseControlUnit>(&exceptions_->control.units[index]);
    Require(phase!=nullptr,Error::kControl);return phase->block;
  }
  const analysis::WorkBlock& DecisionBlock(const ControlNode& node) const {
    Require(std::holds_alternative<std::monostate>(node.synthetic), Error::kControl);
    if (exceptions_) {
      const auto index = static_cast<std::size_t>(&node - control_.nodes.data());
      Require(index < exceptions_->control.units.size(), Error::kControl);
      const auto* phase = std::get_if<PhaseControlUnit>(&exceptions_->control.units[index]);
      Require(phase && phase->block == SourceBlock(node), Error::kControl);
    }
    Require(SourceBlock(node).value < graph_.blocks.size(), Error::kControl);
    return graph_.blocks[SourceBlock(node).value];
  }
  const SelectionRegion* DecisionSelection(const ControlNode& node) const {
    if (!node.arms || !node.next) return nullptr;
    const auto branch = DecisionPredicate(node);
    if (logical_branches_.empty() || !logical_branches_[branch.value] ||
        (evaluation_.operations[branch.value].kind != EvaluationKind::kLogicalValue &&
         evaluation_.operations[branch.value].kind != EvaluationKind::kRoot)) return nullptr;
    const auto& selection = logicals_[*logical_branches_[branch.value]];
    if (selection.parent || selection.prefix_parent ||
        SourceBlock(control_.nodes[node.next->value]) != selection.join) return nullptr;
    return &selection;
  }
  analysis::OpId DecisionPredicate(const ControlNode& node) const {
    const auto& block = DecisionBlock(node);
    if (exceptions_) {
      const auto& phase = graph_.phases[SourceBlock(node).value];
      Require(phase.phase == analysis::ExceptionPhase::kCommit && phase.operation &&
          analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[phase.operation->value].operation), Error::kControl);
      return *phase.operation;
    }
    Require(block.op_count != 0, Error::kControl);
    const analysis::OpId op{block.first_op.value + block.op_count - 1};
    Require(analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[op.value].operation), Error::kControl);
    return op;
  }
  bool OwnedExpressionPrefix(analysis::OpId id) const {
    // The operand certificates identify events checked inside their owning
    // expression. Their original operation placements remain available.
    return LiteralFieldPrefix(evaluation_, id) || LiteralSelectionRoot(evaluation_, id) || evaluation_.argument_prefixes.Owns(id) ||
        (!original_prefixes_.empty() && original_prefixes_[id.value]) ||
        (id.value < evaluation_.phase_prefixes.size() && evaluation_.phase_prefixes[id.value]);
  }
  void DecisionOperation(analysis::OpId op, StmtId parent, std::uint32_t child,
      ExprId* condition = nullptr, std::optional<analysis::OpId> root = {},
      std::optional<analysis::OpId> predicate = {}) {
    LocationScope witness(*this, At(op));
    const auto& original = graph_.ops[op.value];
    if (original.life != analysis::ValueLife::kLive) return;
    if (exceptions_) {
      Require(root.has_value(), Error::kControl);
      Require(exceptions_->ExpressionCatchScope(graph_, op) == exceptions_->ExpressionCatchScope(graph_, *root), Error::kPlacement);
      std::uint32_t empty = 0;
      edges_->Stage(op, BlockStmt{}, empty, condition);
    }
    const auto kind = evaluation_.operations[op.value].kind;
    if (exceptions_ && analysis::IsValueOperation<analysis::ValueBranch>(original.operation)) {
      // An exception save can be scheduled before a pure branch whose
      // selected arm throws. Consume the save above even though the
      // branch itself is checked at Commit.
      const auto& block = graph_.blocks[original.block.value];
      Require((kind == EvaluationKind::kRoot || kind == EvaluationKind::kLogicalValue) &&
          block.edge_count == 1 && !edges_->HasCopies(block.first_edge), Error::kControl);
      return;
    }
    const auto& placement = tree_.operations[*placements_[op.value]].node;
    if (const auto* anchor = std::get_if<AnchorId>(&placement)) {
      // IndexPlacements independently proves the semantic reason for each
      // anchor (including actual initialized-cell facts). Only its boundary
      // belongs to this control consumer; no second producer-list admission.
      const auto* boundary = std::get_if<BlockBoundary>(&sequences_.Anchor(*anchor));
      Require(boundary && boundary->block == parent && boundary->index == child, Error::kSequence);
      Require(!IsEnvironmentState(original.operation), Error::kPlacement);
      return;
    }
    if (const auto* property = std::get_if<PropertyId>(&placement)) {
      // A literal commit is owned by its allocation expression, not a second
      // expression at the decision boundary. IndexPlacements established this
      // unique PropertyId; Objects and OperandCheck independently recheck its
      // allocation, order, key/value and exception correspondence. Keep all
      // other property/root dispositions refused (decision_literal_test).
      Require(kind == EvaluationKind::kInitializer &&
          flow_.Initializer(op) == *property &&
          tree_.properties[property->value].origin.value == original.origin.value,
          Error::kPlacement);
      return;
    }
    const bool for_of = iteration_ && kind == EvaluationKind::kForOfEvent;
    if (for_of || (enumeration_ && kind == EvaluationKind::kForInEvent)) {
      // IndexPlacements bound this occurrence to the verified native loop.
      // A lazy expression may carry pure protocol transport, never a second
      // acquisition/advance event or an effectful statement in that position.
      Require((for_of ? IsForOfTransport(graph_, evaluation_, op) : IsForInTransport(graph_, evaluation_, op)) &&
          std::holds_alternative<StmtId>(placement) &&
          flow_.statements[op.value] == std::get<StmtId>(placement), Error::kPlacement);
      return;
    }
    // Reconstruct the load/guard boundary independently: the checked native
    // read executes once at the original guard, not at the raw load or again
    // when the enclosing shared decision is printed.
    if (GuardedInput(evaluation_, op)) return;
    const auto source = kind == EvaluationKind::kGuardedCellRead ? *GuardedPeer(evaluation_, op) : op;
    const auto source_kind = evaluation_.operations[source.value].kind;
    if (kind == EvaluationKind::kGuardedCellRead)
      Require(flow_.expressions[source.value] == flow_.expressions[op.value], Error::kPlacement);
    // Actual expression ownership/operands are checked by the common consumers;
    // a shared decision does not give the operation another executable root.
    if ((source_kind != EvaluationKind::kRoot || OwnedExpressionPrefix(source)) &&
        std::holds_alternative<ExprId>(placement)) return;
    if (source_kind == EvaluationKind::kRoot && !analysis::IsValueOperation<analysis::ValueJump>(original.operation)) {
      // Check the retained expression and its position, independently of
      // whether the original operation can supply another operation's value.
      Require(exceptions_ && condition && std::holds_alternative<ExprId>(placement) &&
          !analysis::IsValueOperation<analysis::ValueBranch>(original.operation) &&
          !analysis::IsValueOperation<analysis::ValueReturn>(original.operation) &&
          !analysis::IsValueOperation<analysis::ValueThrow>(original.operation), Error::kPlacement);
      const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[condition->value].expression);
      Require(sequence && predicate && tree_.expressions[condition->value].origin.value ==
          graph_.ops[predicate->value].origin.value, Error::kSequence);
      RootExpression(source, sequence->left); *condition = sequence->right;
      return;
    }
    throw Error::kPlacement;
  }
  void PrivateBindingUses(TemporaryReason reason, std::span<const std::uint8_t> permitted) {
    if (permitted.empty()) return;
    // Every access to each private cell belongs to its checked occurrence.
    // A name/reason alone cannot authorize an extra read, write, or capture.
    for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
      const auto& expression = tree_.expressions[i].expression;
      std::optional<SymbolId> symbol;
      if (const auto* read = std::get_if<SymbolExpr>(&expression)) symbol = read->symbol;
      if (const auto* assignment = std::get_if<AssignmentExpr>(&expression))
        if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) symbol = target->symbol;
      if (const auto* update = std::get_if<UpdateExpr>(&expression)) symbol = update->symbol;
      if (symbol && tree_.symbols[symbol->value].temporary == reason)
        Require(permitted[i], Error::kSnapshot);
    }
    for (const auto symbol : tree_.closure_captures) {
      Require(tree_.symbols[symbol.value].temporary != reason, Error::kSnapshot);
    }
  }
  bool RetainedLiteralStatement(analysis::OpId id, const BlockStmt& block, std::uint32_t& child) {
    const auto owner = RetainedLiteralCommitOwner(evaluation_, id);
    if (!owner) return false;
    Require(child < block.child_count, Error::kSequence);
    const auto statement = sequences_.Child(block.first_child + child++);
    const auto& node = tree_.statements[statement.value];
    const auto* expression = std::get_if<ExpressionStmt>(&node.statement);
    Require(expression && node.origin.value == graph_.ops[owner->value].origin.value, Error::kPlacement);
    flow_.statements[owner->value] = statement;
    RootExpression(*owner, expression->expression);
    return true;
  }
  void NormalEdges(const analysis::WorkBlock& source, const BlockStmt& block, std::uint32_t& child) {
    std::uint8_t normal = 0;
    for (std::uint8_t e = 0; e < source.edge_count; ++e) {
      const analysis::EdgeId edge{source.first_edge.value + e};
      if (exceptions_ && graph_.edges[edge.value].kind == analysis::FlowEdgeKind::kException) continue;
      Require(++normal == 1, Error::kControl);
      edges_->Consume(edge, block, child);
    }
  }
  void DecisionStatements(ControlId at, StmtId parent, std::uint32_t& child,
      std::size_t& pending, bool predicate) {
    const auto& node = control_.nodes[at.value];
    const auto& source = DecisionBlock(node);
    if (predicate) {
      const auto branch = DecisionPredicate(node);
      if (exceptions_) {
        // The incoming path has checked the Before operations. Leave the
        // predicate's original Commit and edge copies to StatementDecision.
        std::uint32_t empty = 0;
        edges_->Stage(branch, BlockStmt{}, empty);
        return;
      }
    }
    const auto commit = exceptions_ && node.arms ?
        std::optional{DecisionPredicate(node)} : std::nullopt;
    const auto count = commit ? 1U : source.op_count - static_cast<unsigned>(predicate);
    bool switched = false; std::optional<ControlId> follow;
    Operations(at, {at, parent}, node, source, commit, 0, count, child, pending, switched, follow);
    Require(!switched, Error::kControl);
    if (!node.arms) NormalEdges(source, sequences_.Block(parent), child);
  }
  void StatementDecision(const ControlNode& root, StmtId wrapper, std::size_t& pending) {
    Require(root.decision && root.arms, Error::kControl);
    const auto root_predicate = DecisionPredicate(root);
    const TreeOriginId origin{graph_.ops[root_predicate.value].origin.value};
    const auto& top = sequences_.Block(wrapper);
    Require(top.child_count == 2 && tree_.statements[wrapper.value].origin == origin, Error::kSequence);
    const auto gates = sequences_.Child(top.first_child);
    const auto& body = sequences_.Block(gates);
    Require(tree_.statements[gates.value].origin == origin, Error::kPlacement);
    InheritNativeActivation(body.scope, top.scope);
    const auto local_break = [&](const BlockStmt& block, std::uint32_t& child, StmtId target, TreeOriginId here) {
      Require(child < block.child_count, Error::kSequence);
      const auto statement = sequences_.Child(block.first_child + child++);
      const auto& node = tree_.statements[statement.value];
      const auto* jump = std::get_if<BreakStmt>(&node.statement);
      Require(jump && jump->target == target && node.origin == here && child == block.child_count, Error::kControl);
    };
    const auto* part = &root;
    std::uint32_t child = 0;
    bool selected_taken = root.arms->taken.has_value();
    for (;;) {
      const auto& source = DecisionBlock(*part);
      const auto branch = DecisionPredicate(*part);
      const TreeOriginId here{graph_.ops[branch.value].origin.value};
      Require(child < body.child_count, Error::kSequence);
      const auto statement = sequences_.Child(body.first_child + child++);
      const auto& node = tree_.statements[statement.value];
      const auto* predicate = std::get_if<IfStmt>(&node.statement);
      Require(predicate && !predicate->alternate && node.origin == here, Error::kControl);
      const auto& selected = sequences_.Block(predicate->consequent);
      Require(tree_.statements[predicate->consequent.value].origin == here, Error::kPlacement);
      if (part != &root) Require(flow_.expressions[branch.value] == predicate->condition, Error::kPlacement);
      flow_.expressions[branch.value] = predicate->condition;
      flow_.branch_polarity[branch.value] = selected_taken ? BranchPolarity::kTaken : BranchPolarity::kFallthrough;
      const analysis::EdgeId accepted{source.first_edge.value + (selected_taken ? 0U : 1U)};
      const analysis::EdgeId rejected{source.first_edge.value + (selected_taken ? 1U : 0U)};
      std::uint32_t selected_child = 0;
      edges_->Consume(accepted, selected, selected_child);
      local_break(selected, selected_child, gates, here);
      edges_->Consume(rejected, body, child);
      if (!part->decision) {
        const auto fallback = selected_taken ? part->arms->fallthrough : part->arms->taken;
        if (fallback) {
          Require(child < body.child_count, Error::kSequence);
          Arm(fallback, sequences_.Child(body.first_child + child++), here, rejected, pending, false);
        }
        local_break(body, child, wrapper, here);
        break;
      }

      auto next = part->decision->evaluate;
      const auto branch_unit = part->decision->predicate.value_or(next);
      while (next != branch_unit) {
        const auto& linear = control_.nodes[next.value];
        if (DecisionStatementRegion(control_, next, part->decision->prefix, exceptions_,
            [&](const ControlNode& candidate) { return DecisionSelection(candidate); })) {
          Require(child < body.child_count, Error::kSequence);
          if (evaluation_.cells && !evaluation_.cells->deferred.empty()) {
            // Locate the next original gate. The region verifier must
            // consume exactly the intervening statements and reach its
            // original control boundary, even across a suspended label.
            const auto first = child;
            const auto test = DecisionPredicate(control_.nodes[branch_unit.value]);
            const TreeOriginId boundary{graph_.ops[test.value].origin.value};
            while (child < body.child_count) {
              const auto id = sequences_.Child(body.first_child + child);
              const auto& entry = tree_.statements[id.value];
              if (entry.origin == boundary && std::holds_alternative<IfStmt>(entry.statement)) break;
              ++child;
            }
            Require(child < body.child_count, Error::kSequence);
            Require(pending < tasks_.size(), Error::kResourceLimit);
            tasks_[pending++] = {next, gates, first, branch_unit, child};
            break;
          }
          const auto prefix = sequences_.Child(body.first_child + child++);
          const auto& statement = tree_.statements[prefix.value];
          Require(std::holds_alternative<BlockStmt>(statement.statement) &&
              statement.origin == here, Error::kPlacement);
          InheritNativeActivation(sequences_.Block(prefix).scope, body.scope);
          Require(pending < tasks_.size(), Error::kResourceLimit);
          tasks_[pending++] = {next, prefix, 0, branch_unit};
          break;
        }
        Require(linear.next && ((!linear.arms && !linear.decision) || DecisionSelection(linear)), Error::kControl);
        DecisionStatements(next, gates, child, pending, false);
        next = *linear.next;
      }
      selected_taken = part->decision->shared_on_taken;
      part = &control_.nodes[branch_unit.value];
      DecisionStatements(branch_unit, gates, child, pending, true);
    }
    const auto& first = DecisionBlock(root);
    Arm(root.arms->taken ? root.arms->taken : root.arms->fallthrough,
        sequences_.Child(top.first_child + 1), origin,
        analysis::EdgeId{first.first_edge.value + (root.arms->taken ? 0U : 1U)}, pending, false);
  }
  bool DecisionCopies(const analysis::WorkBlock& block) const {
    return edges_->HasCopies(block.first_edge) || edges_->HasCopies(analysis::EdgeId{block.first_edge.value + 1});
  }
  // An expression placement is a proposal only. Reconstruct the chain
  // from the verified control arms and consume each physical edge once.
  bool GuardChain(const ControlNode& root, const IfStmt& syntax, StmtId parent,
                  std::uint32_t child, std::size_t& pending) {
    if (!GuardBody(root) || syntax.alternate) return false;
    const auto* part = &root;
    auto expression = syntax.condition;
    const auto root_op = DecisionPredicate(root);
    std::optional<analysis::WorkBlockId> stop;
    while (true) {
      const auto body = *GuardBody(*part);
      const auto& next = control_.nodes[body.value];
      const bool more = !next.next && GuardBody(next) &&
          decision_branches_[DecisionPredicate(next).value] == kPendingGuard;
      if (!more && part == &root) return false;
      const auto& block = DecisionBlock(*part);
      const auto at = DecisionPredicate(*part).value;
      const bool taken = part->arms->taken.has_value();
      Require(block.edge_count == 2 && !DecisionCopies(block), Error::kControl);
      auto condition = expression;
      if (more) {
        const auto& wrapper = tree_.expressions[expression.value];
        const auto* logical = std::get_if<LogicalExpr>(&wrapper.expression);
        Require(logical && logical->operation == TreeLogical::kAnd &&
            wrapper.origin.value == graph_.ops[at].origin.value, Error::kControl);
        condition = logical->left;
        expression = logical->right;
      }
      if (part != &root) {
        Require(decision_branches_[at] == kPendingGuard, Error::kPlacement);
        if (control_.forward_regions) {
          Require(!forward_prefixes_[part->block.value].value_or(0) &&
                  std::holds_alternative<std::monostate>(next.synthetic), Error::kControl);
        }
        decision_branches_[at] = 0;
        --pending_guards_;
        for (auto i = block.first_op.value; i < at; ++i) {
          if (graph_.ops[i].life != analysis::ValueLife::kLive) continue;
          Require(evaluation_.operations[i].kind == EvaluationKind::kInline, Error::kPlacement);
          DecisionOperation(analysis::OpId{i}, parent, child);
        }
      }
      DecisionEnd end{part, taken};
      if (part->decision) {
        // The OR proof consumes every internal transfer and its final miss.
        // Only the selected edge at the head remains for the outer AND.
        end = VerifyDecisionOperands(*part, condition, false, parent, child);
        Require(!end.Fallback(), Error::kControl);
      } else {
        flow_.expressions[at] = condition;
        flow_.branch_polarity[at] = taken ? BranchPolarity::kTaken : BranchPolarity::kFallthrough;
        std::uint32_t omitted = 0;
        edges_->Consume(analysis::EdgeId{block.first_edge.value + (taken ? 1U : 0U)}, BlockStmt{}, omitted);
      }
      if (part != &root) {
        const auto& placed = tree_.operations[*placements_[at]].node;
        Require(std::get_if<ExprId>(&placed) && std::get<ExprId>(placed) == flow_.expressions[at],
                Error::kPlacement);
      }
      const auto& last = DecisionBlock(*end.last);
      Require(last.edge_count == 2, Error::kControl);
      const auto miss = graph_.edges[last.first_edge.value + (end.taken ? 1U : 0U)].target;
      Require(!stop || *stop == miss, Error::kControl);
      stop = miss;
      std::uint32_t empty = 0;
      const analysis::EdgeId selected{block.first_edge.value + (taken ? 0U : 1U)};
      if (!more) {
        // A nested guard must finish inside this arm, at its original
        // physical continuation, before control returns to the parent.
        if (parent != tree_.body || control_.forward_regions) {
          Require(root.next.has_value(), Error::kControl);
          const auto& join = control_.nodes[root.next->value];
          Require(std::holds_alternative<std::monostate>(join.synthetic) &&
                  join.block == miss, Error::kControl);
        }
        Arm(body, syntax.consequent, TreeOriginId{graph_.ops[root_op.value].origin.value}, selected, pending);
        return true;
      }
      edges_->Consume(selected, BlockStmt{}, empty);
      part = &next;
    }
  }

  DecisionEnd VerifyDecisionOperands(const ControlNode& node, ExprId expression,
      bool alternate, StmtId parent, std::uint32_t child) {
    const auto root_predicate = DecisionPredicate(node);
    const auto* part = &node;
    bool selected_taken = node.arms->taken.has_value();
    std::optional<ControlId> linear_start;
    while (true) {
      const auto& block = DecisionBlock(*part);
      const bool copies = DecisionCopies(block);
      const auto at = DecisionPredicate(*part).value;
      auto condition = expression;
      if (part->decision) {
        const auto* logical = std::get_if<LogicalExpr>(&tree_.expressions[expression.value].expression);
        Require(logical && logical->operation == TreeLogical::kOr, Error::kControl);
        condition = logical->left; expression = logical->right;
      }
      if (linear_start) {
        auto next = *linear_start;
        const auto terminal = ControlId{static_cast<std::uint32_t>(part - control_.nodes.data())};
        while (next != terminal) {
          const auto& linear = control_.nodes[next.value];
          const auto& path = DecisionBlock(linear);
          Require(linear.next && ((!linear.arms && !linear.decision) || DecisionSelection(linear)), Error::kControl);
          for (std::uint32_t i = 0; i < path.op_count; ++i) {
            const analysis::OpId op{path.first_op.value + i};
            if (!exceptions_ && evaluation_.operations[op.value].kind == EvaluationKind::kLogicalValue) {
              const auto* selection = DecisionSelection(linear);
              Require(selection && selection->branch == op, Error::kControl);
              LogicalValue(*selection, parent, child);
            } else DecisionOperation(op, parent, child, &condition, root_predicate, analysis::OpId{at});
          }
          if (exceptions_) if (const auto* selection = DecisionSelection(linear)) {
            Require(exceptions_->ExpressionCatchScope(graph_, selection->branch) == exceptions_->ExpressionCatchScope(graph_, root_predicate),
                Error::kPlacement);
            if (evaluation_.operations[selection->branch.value].kind == EvaluationKind::kLogicalValue) {
              LogicalValue(*selection, parent, child);
            } else {
              const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[condition.value].expression);
              Require(sequence && tree_.expressions[condition.value].origin.value == graph_.ops[at].origin.value,
                  Error::kSequence);
              const auto& placement = tree_.operations[*placements_[selection->branch.value]].node;
              Require(std::get_if<ExprId>(&placement) && std::get<ExprId>(placement) == sequence->left, Error::kPlacement);
              LogicalAssignment(*selection, sequence->left, parent, child);
              condition = sequence->right;
            }
          }
          for (std::uint8_t e = 0; !DecisionSelection(linear) && e < path.edge_count; ++e) {
            const analysis::EdgeId edge{path.first_edge.value + e};
            if (graph_.edges[edge.value].kind == analysis::FlowEdgeKind::kException) continue;
            std::uint32_t empty = 0;
            edges_->Consume(edge, BlockStmt{}, empty);
          }
          next = *linear.next;
        }
      }
      // EmbeddedStages has already checked a catch save on this predicate's
      // expression. The Commit still owns the underlying condition and its
      // distinct outgoing edge copies.
      condition = StageValue(condition);
      if (copies) {
        const auto* choice = std::get_if<ConditionalExpr>(&tree_.expressions[condition.value].expression);
        Require(choice, Error::kControl);
        edges_->Decision(analysis::EdgeId{block.first_edge.value + (selected_taken ? 0U : 1U)}, choice->consequent, true);
        edges_->Decision(analysis::EdgeId{block.first_edge.value + (selected_taken ? 1U : 0U)}, choice->alternate, false);
        condition = choice->condition;
      }
      flow_.expressions[at] = condition;
      flow_.branch_polarity[at] = selected_taken ? BranchPolarity::kTaken : BranchPolarity::kFallthrough;
      if (part != &node) {
        Require(std::get_if<ExprId>(&tree_.operations[*placements_[at]].node) &&
            std::get<ExprId>(tree_.operations[*placements_[at]].node) == condition, Error::kPlacement);
        if (exceptions_) {
          std::uint32_t empty = 0;
          edges_->Stage(analysis::OpId{at}, BlockStmt{}, empty);
        } else for (std::uint32_t i = 0; i + 1 < block.op_count; ++i)
          DecisionOperation(analysis::OpId{block.first_op.value + i}, parent, child);
      }
      for (std::uint8_t e = 0; !copies && e < block.edge_count; ++e) {
        if (part == &node && e == (node.arms->taken ? 0U : 1U)) continue;
        // A retained final fallback owns its original transfer in the alternate.
        if (!part->decision && alternate && e == (selected_taken ? 1U : 0U)) continue;
        std::uint32_t empty = 0;
        edges_->Consume(analysis::EdgeId{block.first_edge.value + e}, BlockStmt{}, empty);
      }
      if (!part->decision) break;
      const auto& decision = *part->decision;
      linear_start = decision.evaluate;
      const auto predicate = decision.predicate.value_or(*linear_start);
      selected_taken = decision.shared_on_taken;
      part = &control_.nodes[predicate.value];
    }
    return {part, selected_taken};
  }

  void Decision(const ControlNode& node, const IfStmt& syntax, StmtId parent,
      std::uint32_t child, std::size_t& pending) {
    const auto& root = DecisionBlock(node);
    const auto root_predicate = DecisionPredicate(node);
    const auto [part, selected_taken] = VerifyDecisionOperands(node, syntax.condition,
        syntax.alternate.has_value(), parent, child);
    const TreeOriginId origin{graph_.ops[root_predicate.value].origin.value};
    Arm(node.arms->taken ? node.arms->taken : node.arms->fallthrough, syntax.consequent, origin,
        analysis::EdgeId{root.first_edge.value + (node.arms->taken ? 0U : 1U)}, pending, !DecisionCopies(root));
    const auto fallback = selected_taken ? part->arms->fallthrough : part->arms->taken;
    Require(fallback.has_value() == syntax.alternate.has_value(), Error::kControl);
    if (fallback) {
      const auto& last = DecisionBlock(*part);
      const auto predicate = DecisionPredicate(*part);
      Arm(fallback, *syntax.alternate, TreeOriginId{graph_.ops[predicate.value].origin.value},
          analysis::EdgeId{last.first_edge.value + (selected_taken ? 1U : 0U)}, pending, !DecisionCopies(last));
    }
  }
  void LogicalBranch(const SelectionRegion& region, StmtId statement, StmtId parent, std::uint32_t child) {
    const auto root = std::get<ExpressionStmt>(tree_.statements[statement.value].statement).expression;
    Require(tree_.statements[statement.value].origin.value == graph_.ops[region.branch.value].origin.value,
        Error::kPlacement);
    LogicalAssignment(region, root, parent, child);
  }
  ExprId StageValue(ExprId expression) const {
    return flow_.staged_values.empty() ? expression : flow_.staged_values[expression.value].value_or(expression);
  }
  void LogicalAssignment(const SelectionRegion& region, ExprId root, StmtId parent, std::uint32_t child) {
    const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[root.value].expression);
    Require(assignment != nullptr, Error::kPlacement);
    const auto* target = std::get_if<SymbolTarget>(&assignment->target);
    Require(target && tree_.expressions[root.value].origin.value == graph_.ops[region.branch.value].origin.value, Error::kPlacement);
    Selection(region, assignment->value, target->symbol, parent, child);
  }
  void LogicalValue(const SelectionRegion& region, StmtId parent, std::uint32_t child) {
    const auto root = flow_.expressions[region.branch.value];
    Require(root.has_value(), Error::kPlacement);
    Selection(region, *root, {}, parent, child);
  }
  bool SelectionOrigin(const SelectionRegion& region, ExprId expression) const {
    const auto origin = tree_.expressions[expression.value].origin;
    const TreeOriginId branch{graph_.ops[region.branch.value].origin.value};
    if (origin == branch) return true;
    // A transparent conversion can share either conditional or logical syntax
    // with its original branch. The independent correspondence pass proves
    // every combined site's membership and unique expression ownership.
    if (std::holds_alternative<CombinedOrigin>(tree_.origins[origin.value])) return true;
    const auto input = evaluation_.operations[region.branch.value].consumer;
    if (!exceptions_ || !input) return false;
    const auto* owner = std::get_if<analysis::OpId>(&graph_.uses[input->value].owner);
    if (!owner || owner->value >= evaluation_.phase_transports.size() || !evaluation_.phase_transports[owner->value]) return false;
    return origin.value == graph_.ops[owner->value].origin.value;
  }
  void Selection(const SelectionRegion& region, ExprId expression, std::optional<SymbolId> target,
      StmtId parent, std::uint32_t child) {
    std::size_t pending = 1;
    selection_tasks_[0] = {static_cast<std::size_t>(&region - logicals_.data()), expression, target};
    while (pending) {
      const auto task = selection_tasks_[--pending]; const auto& current = logicals_[task.region];
      // Prefixes and arms share the same bounded worklist. A nested selection
      // retains its own representation, independently of its parent's syntax.
      const auto queue_prefix = [&](analysis::OpId branch) {
        Require(logical_branches_[branch.value].has_value(), Error::kPlacement);
        const auto index = *logical_branches_[branch.value];
        Require(logicals_[index].prefix_parent == current.branch && flow_.expressions[branch.value] &&
            evaluation_.operations[branch.value].kind == EvaluationKind::kLogicalValue &&
            pending < selection_tasks_.size(), Error::kPlacement);
        selection_tasks_[pending++] = {index, *flow_.expressions[branch.value], {}};
      };
      for (const auto id : current.prefix_regions) queue_prefix(DecisionPredicate(control_.nodes[id.value]));
      for (const auto branch : current.arm_prefixes) queue_prefix(branch);
      if (!current.consequent) {
        const auto* logical = std::get_if<LogicalExpr>(&tree_.expressions[task.expression.value].expression);
        Require(logical && logical->operation == current.operation &&
            flow_.expressions[current.boolean.value] == task.expression, Error::kPlacement);
        const auto* rhs = std::get_if<analysis::ValueId>(&current.right);
        Require(rhs != nullptr, Error::kPlacement);
        const auto* producer = std::get_if<analysis::OpResult>(&graph_.values[rhs->value].origin);
        Require(producer && flow_.expressions[producer->op.value] == StageValue(logical->right), Error::kPlacement);
        flow_.expressions[current.branch.value] = task.expression;
        MarkLogicalOperation(current.branch, current.operation);
        MarkLogicalOperation(current.boolean, current.operation);
        LogicalTruths(current, logical->left);
        LogicalEdges(current, task.target, StageValue(logical->left), StageValue(logical->right), parent, child);
        continue;
      }
      const auto* conditional = std::get_if<ConditionalExpr>(&tree_.expressions[task.expression.value].expression);
      const auto* logical = std::get_if<LogicalExpr>(&tree_.expressions[task.expression.value].expression);
      Require((current.logical ? logical && logical->operation == current.logical->operation : conditional != nullptr) &&
          SelectionOrigin(current, task.expression), Error::kPlacement);
      auto selected_condition = StageValue(current.logical ? logical->left : conditional->condition);
      const auto* call = FindPhaseSelectionOperand(graph_, evaluation_, current.branch);
      const auto* prefixes = current.original_prefix ? &*current.original_prefix : call ? &call->prefix : nullptr;
      if (prefixes) {
        for (const auto prefix : *prefixes) {
          const auto& node = tree_.expressions[selected_condition.value];
          const auto* sequence = std::get_if<SequenceExpr>(&node.expression);
          Require(sequence && node.origin.value == graph_.ops[current.branch.value].origin.value, Error::kPlacement);
          RootExpression(prefix, sequence->left);
          selected_condition = sequence->right;
        }
      }
      ExprId consequent, alternate;
      if (current.logical) {
        consequent = current.logical->keep_consequent ? selected_condition : logical->right;
        alternate = current.logical->keep_consequent ? logical->right : selected_condition;
        flow_.expressions[current.branch.value] = task.expression;
        for (const auto& test : current.tests) {
          Require(flow_.expressions[test.operation.value] == task.expression, Error::kPlacement);
          MarkSelectionTruth(test.operation, {current.logical->shared_owner.value_or(current.branch),
              current.logical->value, selected_condition, current.logical->input, test.meaning});
          MarkLogicalOperation(test.operation, current.logical->operation);
        }
      } else {
        consequent = conditional->consequent; alternate = conditional->alternate;
        const auto tail = [&](ExprId expression, bool keep) {
          for (const auto effect : current.ArmEffects(keep)) {
            const auto& node = tree_.expressions[expression.value];
            const auto* sequence = std::get_if<SequenceExpr>(&node.expression);
            Require(sequence && node.origin.value == graph_.ops[current.branch.value].origin.value, Error::kPlacement);
            RootExpression(effect, sequence->left);
            expression = sequence->right;
          }
          return expression;
        };
        consequent = tail(consequent, true);
        alternate = tail(alternate, false);
      }
      if (!current.logical && current.conditions.empty()) {
        Require(flow_.expressions[current.boolean.value] == selected_condition, Error::kPlacement);
      } else if (!current.logical) {
        auto condition = selected_condition;
        const auto& condition_prefixes = current.original_prefix ? current.original_condition_prefixes :
            call ? call->condition_prefixes : current.original_condition_prefixes;
        std::size_t prefix_at = 0;
        for (std::size_t i = 0; i < current.conditions.size(); ++i) {
          const auto& scalar = current.conditions[i];
          auto expression = condition;
          if (i + 1 != current.conditions.size()) {
            const auto* logical = std::get_if<LogicalExpr>(&tree_.expressions[condition.value].expression);
            Require(logical && logical->operation == TreeLogical::kOr, Error::kControl);
            expression = logical->left; condition = logical->right;
          }
          while (prefix_at < condition_prefixes.size() && condition_prefixes[prefix_at].branch == scalar.branch) {
            const auto& prefix = condition_prefixes[prefix_at++];
            const auto& node = tree_.expressions[expression.value];
            const auto* sequence = std::get_if<SequenceExpr>(&node.expression);
            Require(sequence && node.origin.value == graph_.ops[scalar.branch.value].origin.value, Error::kPlacement);
            RootExpression(prefix.operation, sequence->left); expression = sequence->right;
          }
          flow_.branch_polarity[scalar.branch.value] = scalar.shared_on_taken ? BranchPolarity::kTaken : BranchPolarity::kFallthrough;
          if (i == 0) flow_.branch_predicates[scalar.branch.value] = expression;
          else Require(flow_.expressions[scalar.branch.value] == expression, Error::kPlacement);
        }
        Require(prefix_at == condition_prefixes.size(), Error::kPlacement);
      }
      if (!current.conditions.empty()) {
        auto shared = current.HasSharedInputs() ? current.conditions.begin() + 1 : current.conditions.end();
        for (const auto id : current.condition_blocks) {
          // Projected control units are not phase blocks; map like the builder.
          const auto& block = graph_.blocks[SourceBlock(control_.nodes[id.value]).value];
          for (std::uint32_t i = 0; i < block.op_count; ++i) {
            const analysis::OpId op{block.first_op.value + i};
            if (analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[op.value].operation) ||
                evaluation_.operations[op.value].kind == EvaluationKind::kModuleGuard) continue;
            if ((op.value < evaluation_.phase_prefixes.size() && evaluation_.phase_prefixes[op.value]) ||
                (!original_prefixes_.empty() && original_prefixes_[op.value])) {
              Require(flow_.expressions[op.value].has_value(), Error::kPlacement);
              continue;
            }
            DecisionOperation(op, parent, child, nullptr, exceptions_ ? std::optional{current.branch} : std::nullopt);
          }
          for (std::uint8_t i = 0; i < block.edge_count; ++i) {
            std::uint32_t empty = 0;
            const analysis::EdgeId edge{block.first_edge.value + i};
            // A protected condition can throw while establishing its value.
            // Its snapshots belong to Stage/Catch, never to normal arm copies.
            if (graph_.edges[edge.value].kind == analysis::FlowEdgeKind::kException) continue;
            // A bare arm leaves a condition block; LogicalEdges selects it.
            if (edge == current.keep_input || edge == current.evaluate_input) continue;
            if (shared != current.conditions.end() && shared->shared_input == edge) { ++shared; continue; }
            edges_->Consume(edge, BlockStmt{}, empty);
          }
        }
        Require(shared == current.conditions.end(), Error::kControl);
      }
      const auto arm = [&](const SelectionOperand& input, ExprId actual) {
        actual = StageValue(actual);
        if (current.logical && current.logical->shared_right) {
          if (const auto* nested = std::get_if<SelectionChild>(&input)) {
            Require(logical_branches_[nested->branch.value].has_value(), Error::kPlacement);
            const auto index = *logical_branches_[nested->branch.value];
            const auto& part = logicals_[index];
            Require(part.parent == current.branch && part.merged == current.merged &&
                part.logical && part.logical->shared_owner == current.logical->shared_owner.value_or(current.branch) &&
                flow_.expressions[nested->branch.value] == task.expression && pending < selection_tasks_.size(), Error::kPlacement);
            selection_tasks_[pending++] = {index, task.expression, task.target};
            return;
          }
          const auto* snapshot = std::get_if<SelectionSnapshot>(&input);
          actual = snapshot && ResolveEvaluationValue(evaluation_, snapshot->value) == current.logical->value
              ? selected_condition : logical->right;
        }
        if (const auto* assignment = std::get_if<SelectionAssignment>(&input)) {
          const auto producer = AssignmentProducer(evaluation_, assignment->input);
          Require(producer && evaluation_.operations[producer->value].kind == EvaluationKind::kPhiInput &&
              evaluation_.operations[producer->value].consumer == assignment->input &&
              flow_.expressions[producer->value] == actual, Error::kPlacement);
          return;
        }
        if (const auto* snapshot = std::get_if<SelectionSnapshot>(&input)) {
          if (current.logical && actual == selected_condition &&
              ResolveEvaluationValue(evaluation_, snapshot->value) == current.logical->value) {
            if (!evaluation_.logical_values.empty()) {
              const auto inner = evaluation_.logical_values[current.logical->value.value];
              // Match an embedded subtree by both identity and its original
              // consumer. Saved phased values instead follow SnapshotValue.
              if (inner && flow_.expressions[inner->value] == actual &&
                  evaluation_.operations[inner->value].consumer == current.logical->input)
                return;
            }
            const auto* result = std::get_if<analysis::OpResult>(&graph_.values[current.logical->value.value].origin);
            if (result && evaluation_.operations[result->op.value].kind == EvaluationKind::kLogicalLeft &&
                evaluation_.operations[result->op.value].consumer == current.logical->input) {
              // This exact operand already owns the original test and keep.
              Require(flow_.expressions[result->op.value] == actual, Error::kPlacement);
              return;
            }
            if (result && evaluation_.operations[result->op.value].kind == EvaluationKind::kPredicateSnapshot &&
                evaluation_.operations[result->op.value].consumer == current.logical->input) {
              if (flow_.receivers[result->op.value] != ReceiverValue::kNone) {
                Require(flow_.expressions[result->op.value] == actual, Error::kSnapshot);
                return;
              }
              // PredicateSnapshots already bound a direct native parameter
              // read through RootExpression. The keep arm uses that same
              // occurrence without introducing a synthetic assignment.
              if (flow_.expressions[result->op.value] == actual) {
                const auto binding = NativeBinding(actual);
                if (binding && flow_.snapshots[result->op.value] == binding) return;
              }
              const auto* save = std::get_if<AssignmentExpr>(&tree_.expressions[actual.value].expression);
              const auto* target = save ? std::get_if<SymbolTarget>(&save->target) : nullptr;
              Require(save && target && flow_.snapshots[result->op.value] == target->symbol &&
                  flow_.expressions[result->op.value] == save->value, Error::kSnapshot);
              return;
            }
          }
          // `(a || b) ?? c` read by two tests: the first saved it; the kept
          // value is that save or its symbol.
          if (const auto kept = ResolveEvaluationValue(evaluation_, snapshot->value); SavedSelection(evaluation_, kept)) {
            const auto& node = tree_.expressions[actual.value].expression;
            const auto* read = std::get_if<SymbolExpr>(&node);
            const auto* save = std::get_if<AssignmentExpr>(&node);
            const auto* target = save ? std::get_if<SymbolTarget>(&save->target) : nullptr;
            Require(kept.value < flow_.phis.size() && flow_.phis[kept.value] &&
                ((read && read->symbol == *flow_.phis[kept.value]) || (target && target->symbol == *flow_.phis[kept.value])),
                Error::kPlacement);
            return;
          }
          // `(a || b) || c` in a phased function: the kept value is the inner
          // selection, fused into the test the outer selection already read.
          if (exceptions_ && !evaluation_.logical_values.empty() && evaluation_.logical_values[snapshot->value.value]) {
            Require(flow_.expressions[evaluation_.logical_values[snapshot->value.value]->value] == actual, Error::kPlacement);
            return;
          }
          Require(actual.value < tree_.expressions.size(), Error::kPlacement);
          const auto& expression = tree_.expressions[actual.value].expression;
          if (RepeatedEvaluationOperand(graph_, evaluation_, ResolveEvaluationValue(evaluation_, snapshot->value)))
            Require(std::holds_alternative<TreeLiteral>(expression), Error::kPlacement);
          else Require(std::holds_alternative<SymbolExpr>(expression) || std::holds_alternative<ThisExpr>(expression),
              Error::kPlacement);
          // LogicalEdges retains this actual occurrence on its original phi
          // edge. The operand checker verifies the original value or literal.
          return;
        }
        if (const auto* nested = std::get_if<SelectionChild>(&input)) {
          Require(nested->branch.value < logical_branches_.size() && logical_branches_[nested->branch.value], Error::kPlacement);
          const auto index = *logical_branches_[nested->branch.value];
          Require(logicals_[index].parent == current.branch &&
              (logicals_[index].merged == current.merged || logicals_[index].forwarded) &&
              flow_.expressions[nested->branch.value] == actual && pending < selection_tasks_.size(), Error::kPlacement);
          selection_tasks_[pending++] = {index, actual, logicals_[index].forwarded ? std::nullopt : task.target};
        } else {
          const auto producer = std::get<analysis::OpResult>(graph_.values[std::get<analysis::ValueId>(input).value].origin).op;
          Require(flow_.expressions[producer.value] == actual, Error::kPlacement);
        }
      };
      if (!current.copy_arms || !current.keep_input) arm(*current.consequent, consequent);
      if (!current.copy_arms || !current.evaluate_input) arm(current.right, alternate);
      flow_.expressions[current.branch.value] = task.expression;
      if (!current.logical) flow_.conditional_operations[current.branch.value] = 1;
      if (current.logical && current.logical->shared_right) {
        const auto leaf = [&](const SelectionOperand& input) {
          const auto* snapshot = std::get_if<SelectionSnapshot>(&input);
          return snapshot && ResolveEvaluationValue(evaluation_, snapshot->value) == current.logical->value
              ? selected_condition : logical->right;
        };
        consequent = leaf(*current.consequent); alternate = leaf(current.right);
      }
      LogicalEdges(current, task.target, StageValue(consequent), StageValue(alternate), parent, child);
    }
  }

  void MarkLogicalOperation(analysis::OpId operation, TreeLogical logical) {
    if (flow_.logical_operations.empty()) flow_.logical_operations.resize(graph_.ops.size());
    flow_.logical_operations[operation.value] = logical;
  }
  void MarkSelectionTruth(analysis::OpId operation, TreeSelectionTruth truth) {
    if (flow_.selection_truths.empty()) flow_.selection_truths.resize(graph_.ops.size());
    auto& placement = flow_.selection_truths[operation.value];
    Require(!placement, Error::kPlacement);
    placement = truth;
  }
  void LogicalTruths(const SelectionRegion& region,ExprId input) {
    for(const auto& test:region.tests) {
      MarkSelectionTruth(test.operation, {
          region.boolean,region.left,input,graph_.ops[region.boolean.value].first_use,test.meaning});
    }
  }
  void LogicalEdges(const SelectionRegion& region, std::optional<SymbolId> target, ExprId left, ExprId right,
      StmtId parent, std::uint32_t child) {
    if (region.copy_arms) {
      Require(!target, Error::kPlacement);
      if (region.keep_input) edges_->SelectCopies(*region.keep_input, region.merged, left);
      if (region.evaluate_input) edges_->SelectCopies(*region.evaluate_input, region.merged, right);
    } else {
      if (region.keep_input) edges_->Select(*region.keep_input, region.merged, target, left);
      if (region.evaluate_input) edges_->Select(*region.evaluate_input, region.merged, target, right);
      if (region.HasSharedInputs()) for (const auto& condition : region.conditions) {
        if (condition.shared_input) edges_->Select(*condition.shared_input, region.merged, target, left);
      }
    }
    const auto path_anchors = [&](std::optional<ControlId> path, analysis::WorkBlockId terminal) {
      if (!path) { SelectionAnchors(terminal, parent, child); return; }
      while (path) {
        const auto& part = control_.nodes[path->value];
        SelectionAnchors(SourceBlock(part), parent, child);
        if (part.arms && !evaluation_.literal_fields.selections.empty()) {
          const auto branch = DecisionPredicate(part);
          if (const auto* effect = FindLiteralFieldSelection(evaluation_, branch))
            DiscardedControl(*effect, part, parent, child);
        }
        path = part.next;
      }
    };
    if (region.keep) path_anchors(region.keep_path, *region.keep);
    if (region.evaluate) path_anchors(region.evaluate_path, *region.evaluate);
  }
  void SelectionAnchors(analysis::WorkBlockId id, StmtId parent, std::uint32_t child) {
    const auto& block = graph_.blocks[id.value];
    for (std::uint32_t j = 0; j < block.op_count; ++j) {
      const auto at = block.first_op.value + j; const auto& op = graph_.ops[at];
      if (op.life != analysis::ValueLife::kLive || !analysis::IsValueOperation<analysis::ValueJump>(op.operation)) continue;
      const auto* anchor = std::get_if<AnchorId>(&tree_.operations[*placements_[at]].node);
      Require(anchor != nullptr, Error::kPlacement);
      const auto* boundary = std::get_if<BlockBoundary>(&sequences_.Anchor(*anchor));
      Require(boundary && boundary->block == parent && boundary->index == child, Error::kSequence);
    }
  }
  void DiscardedControl(const DiscardedSelection& selection, const ControlNode& node, StmtId parent, std::uint32_t child) {
    Require(node.arms && !node.decision && node.next && SourceBlock(control_.nodes[node.next->value]) == selection.join,
        Error::kControl);
    std::size_t index = 0;
    for (auto at : {node.arms->taken, node.arms->fallthrough}) {
      const auto& arm = selection.arms[index++];
      auto edge = arm.entry;
      for (;;) {
        std::uint32_t empty = 0;
        edges_->Consume(edge, BlockStmt{}, empty);
        if (!at) break;
        const auto& part = control_.nodes[at->value];
        const auto block = SourceBlock(part);
        const auto& row = graph_.blocks[block.value];
        Require(!part.arms && !part.decision && graph_.edges[edge.value].target == block && row.edge_count == 1,
            Error::kControl);
        SelectionAnchors(block, parent, child);
        edge = row.first_edge; at = part.next;
      }
      Require(edge == arm.exit, Error::kControl);
    }
    if (!node.arms->taken && node.arms->fallthrough)
      flow_.branch_polarity[selection.branch.value] = BranchPolarity::kFallthrough;
  }
  void DiscardedFieldExpression(const DiscardedSelection& selection, ExprId expression) {
    const auto& node = tree_.expressions[expression.value];
    Require(node.origin.value == graph_.ops[selection.branch.value].origin.value, Error::kPlacement);
    const bool reversed = flow_.branch_polarity[selection.branch.value] == BranchPolarity::kFallthrough;
    const auto& yes = selection.arms[reversed ? 1 : 0].roots;
    const auto& no = selection.arms[reversed ? 0 : 1].roots;
    const auto condition = flow_.expressions[selection.branch.value];
    const auto verify_arm = [&](std::span<const analysis::OpId> roots, ExprId at) {
      Require(!roots.empty(), Error::kPlacement);
      for (const auto root : roots.first(roots.size() - 1)) {
        const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[at.value].expression);
        Require(sequence, Error::kSequence);
        RootExpression(root, sequence->left); at = sequence->right;
      }
      RootExpression(roots.back(), at);
    };
    if (!yes.empty() && !no.empty()) {
      const auto* conditional = std::get_if<ConditionalExpr>(&node.expression);
      Require(conditional && condition == conditional->condition, Error::kPlacement);
      verify_arm(yes, conditional->consequent); verify_arm(no, conditional->alternate);
    } else {
      const auto* logical = std::get_if<LogicalExpr>(&node.expression);
      Require(logical && condition == logical->left && logical->operation == (yes.empty() ? TreeLogical::kOr : TreeLogical::kAnd),
          Error::kPlacement);
      verify_arm(yes.empty() ? std::span(no) : std::span(yes), logical->right);
    }
  }
  void Try(analysis::TryId id, const BlockStmt& parent, std::uint32_t& child,
      std::size_t& pending) {
    Require(child < parent.child_count && !flow_.tries[id.value], Error::kSequence);
    const auto statement = sequences_.Child(parent.first_child + child++);
    const auto& node = tree_.statements[statement.value];
    const auto* syntax = std::get_if<TryStmt>(&node.statement);
    const auto* origin = std::get_if<TryOrigin>(&tree_.origins[node.origin.value]);
    Require(syntax && syntax->handler && !syntax->finalizer && origin && origin->region == id,
        Error::kControl);
    const auto& planned = *exceptions_->control.regions[id.value];
    const auto& region = exceptions_->regions.regions[id.value];
    Require(region.binding.has_value(), Error::kPlacement);
    const auto parameter = syntax->handler->parameter;
    const auto& symbol = tree_.symbols[parameter.value];
    const auto& body = sequences_.Block(syntax->body);
    const auto& handler = sequences_.Block(syntax->handler->body);
    const auto parent_scope = sequences_.TryParent(statement, parent.scope);
    Require(tree_.statements[syntax->body.value].origin == node.origin &&
        tree_.statements[syntax->handler->body.value].origin == node.origin &&
        tree_.scopes[body.scope.value].parent == parent_scope &&
        tree_.scopes[body.scope.value].kind == ScopeKind::kBlock &&
        tree_.scopes[handler.scope.value].parent == parent_scope &&
        tree_.scopes[handler.scope.value].kind == ScopeKind::kCatch &&
        symbol.scope == handler.scope && symbol.kind == BindingKind::kCatchParameter &&
        symbol.declaration == DeclarationKind::kCatchParameter && !symbol.temporary &&
        !declared_[parameter.value] && !assigned_[parameter.value], Error::kPlacement);
    declared_[parameter.value] = 1;
    auto& binding = flow_.catch_parameters[region.binding->value.value];
    Require(!binding, Error::kPlacement);
    binding = parameter;
    flow_.tries[id.value] = statement;
    Require(tasks_.size() - pending >= 2, Error::kResourceLimit);
    tasks_[pending++] = {planned.handler, syntax->handler->body, 0};
    tasks_[pending++] = {planned.body, syntax->body, 0};
  }
  void ModulePairs() {
    for (const auto& pair : evaluation_.guarded_reads) {
      Require(flow_.expressions[pair.read.value] &&
          flow_.expressions[pair.read.value] == flow_.expressions[pair.guard.value], Error::kPlacement);
    }
    for (const auto& module : evaluation_.modules) {
      const auto read = module.pair.read.value;
      Require(flow_.expressions[read].has_value(), Error::kPlacement);
      if (!module.pair.guard) continue;
      const auto guard = module.pair.guard->value;
      // The evaluation checker proved exact guarded adjacency and effect order.
      // Two PC placements own ONE expression occurrence, not two executions.
      Require(flow_.expressions[read] && flow_.expressions[guard] == flow_.expressions[read], Error::kPlacement);
    }
  }
  void CapturedCells() {
    std::size_t next = 0, next_carried = 0;
    if (incoming_carriers_) {
      const auto& incoming = *incoming_carriers_;
      Require(tree_.identity.contract == SourceContract::kLanguageSourceV10 && evaluation_.cells &&
          incoming.owner == tree_.owner && incoming.revision == graph_.revision &&
          incoming.cfg_revision == graph_.cfg_revision &&
          (!incoming.cells.empty() || !incoming.local_slots.empty()) &&
          incoming.cells.size() == incoming.captures.size() &&
          incoming.value_key.value < tree_.names.size() && tree_.names[incoming.value_key.value] == u"0",
          Error::kPlacement);
      flow_.carried_accesses.resize(graph_.ops.size());
      const auto& plan = evaluation_.cells->cells;
      flow_.guarded_local_slots.resize(incoming.local_slots.size());
      std::optional<CellId> previous;
      std::size_t next_slot = 0;
      for (const auto cell : incoming.local_slots) {
        Require(cell.value < plan.cells.size() && std::holds_alternative<AllocatedCell>(plan.cells[cell.value].storage) &&
            (!previous || *previous < cell) &&
            (cell.value >= evaluation_.cells->deferred.size() || !evaluation_.cells->deferred[cell.value]) &&
            (!carried_ || !carried_->cells[cell.value]), Error::kPlacement);
        previous = cell;
        flow_.guarded_local_slots[next_slot++] = cell;
        IndexWrappedAccesses(cell, plan.cells[cell.value]);
      }
    }
    std::optional<SymbolId> inner;
    if (tree_.class_scope) {
      VerifyClassInnerScope(tree_);
      for (std::uint32_t s = 0; s < tree_.symbols.size(); ++s) {
        if (tree_.symbols[s].kind != BindingKind::kClassInner) continue;
        // The VM-provided class name has no ordinary capture cell. Its
        // declaration belongs to the enclosing native class expression.
        if (tree_.class_scope->Sendable()) {
          Require(!declared_[s], Error::kPlacement);
          declared_[s] = 1;
        } else {
          Require(!inner, Error::kPlacement);
          inner = SymbolId{s};
        }
      }
    }
    if (evaluation_.cells) {
      const auto& cells = evaluation_.cells->cells.cells;
      for (std::size_t i = 0; i < cells.size(); ++i) {
        if (!std::holds_alternative<IncomingCell>(cells[i].storage)) continue;
        const auto incoming = std::get<IncomingCell>(cells[i].storage);
        if (inner) {
          const auto& requirements = tree_.class_scope->Scope().requirements;
          const auto key =
              std::tuple{tree_.class_scope->Owner().family,
                         tree_.class_scope->Owner().member,
                         incoming.depth.value, incoming.slot.value};
          const auto found = std::lower_bound(
              requirements.begin(), requirements.end(), key,
              [&](const auto& r, auto k) {
                return std::tuple{r.owner.family, r.owner.member,
                                  r.incoming.depth.value,
                                  r.incoming.slot.value} < k;
              });
          Require(found != requirements.end() &&
                      std::tuple{found->owner.family, found->owner.member,
                                 found->incoming.depth.value,
                                 found->incoming.slot.value} == key,
                  Error::kPlacement);
          if (found->kind == ClassSelfRequirementKind::kClassInner) {
            const auto symbol = *inner;
            // Member trees retain their checked physical capture transport;
            // initializer trees have no such entry. Neither is a source read
            // of the creator's later public/cache binding.
            if (next < tree_.captures.size() && tree_.captures[next].symbol == symbol)
              ++next;
            Require(!declared_[symbol.value], Error::kPlacement);
            declared_[symbol.value] = 1;
            flow_.cells[i] = symbol;
            flow_.cell_bindings[i] = {CellStorageIdentity(cells[i].storage),
                                      symbol,
                                      tree_.symbols[symbol.value].scope,
                                      {}};
            continue;
          }
        }
        Require(evaluation_.cells->incoming == IncomingCells::kConditional && next < tree_.captures.size(), Error::kPlacement);
        const auto& alias = tree_.captures[next++];
        const auto symbol = alias.symbol;
        Require(symbol.value < tree_.symbols.size(), Error::kPlacement);
        const auto& binding = tree_.symbols[symbol.value];
        Require(binding.kind == BindingKind::kCapture && tree_.capture_scope == binding.scope &&
            binding.declaration == DeclarationKind::kLet && !binding.temporary && !declared_[symbol.value], Error::kPlacement);
        declared_[symbol.value] = 1;
        flow_.cells[i] = symbol;
        flow_.cell_bindings[i]={CellStorageIdentity(cells[i].storage),symbol,binding.scope,{}};
        if (incoming_carriers_ && next_carried < incoming_carriers_->cells.size() &&
            incoming_carriers_->cells[next_carried].value == i) {
          const auto cell = incoming_carriers_->cells[next_carried];
          const auto& checked = incoming_carriers_->captures[next_carried++];
          Require(checked.cell == cell && checked.target == alias.target &&
              checked.target.owner != tree_.owner && checked.origin.binding.owner != tree_.owner,
              Error::kPlacement);
          IndexWrappedAccesses(cell, cells[i]);
        }
      }
    }
    Require(next == tree_.captures.size() &&
        (!incoming_carriers_ || next_carried == incoming_carriers_->cells.size()), Error::kPlacement);
  }
  void IndexWrappedAccesses(CellId cell, const Cell& range) {
    const auto& plan = evaluation_.cells->cells;
    Require(range.first <= plan.accesses.size() && range.count <= plan.accesses.size() - range.first,
        Error::kPlacement);
    for (const auto& access : std::span(plan.accesses).subspan(range.first, range.count)) {
      const auto id = access.operation;
      Require(id.value < graph_.ops.size() && plan.operations[id.value] == cell &&
          !flow_.carried_accesses[id.value], Error::kPlacement);
      LocationScope witness(*this, At(id));
      const auto kind = evaluation_.operations[id.value].kind;
      Require(kind != EvaluationKind::kCellUpdate && kind != EvaluationKind::kAlias &&
          kind != EvaluationKind::kElidedPure, Error::kPlacement);
      const bool load = access.kind == CellAccessKind::kLoad;
      flow_.carried_accesses[id.value] = CarriedAccess{
          cell, load ? CarriedAccessKind::kLoad : CarriedAccessKind::kStore, {}, {}};
      if (load && GuardedInput(evaluation_, id)) {
        const auto guard = *GuardedPeer(evaluation_, id);
        Require(guard.value < graph_.ops.size() && !flow_.carried_accesses[guard.value] &&
            evaluation_.operations[guard.value].kind == EvaluationKind::kGuardedCellRead,
            Error::kPlacement);
        flow_.carried_accesses[guard.value] = CarriedAccess{cell, CarriedAccessKind::kGuard, {}, id};
      }
    }
  }
  void ModuleAliases() {
    for (const auto& alias : tree_.modules) {
      Require(alias.symbol.value < tree_.symbols.size() && !declared_[alias.symbol.value] &&
          tree_.symbols[alias.symbol.value].kind == (alias.local ? BindingKind::kLocal : BindingKind::kModule) &&
          tree_.symbols[alias.symbol.value].scope == (alias.local ? tree_.body_scope : *tree_.module_scope), Error::kPlacement);
      if (!alias.local) declared_[alias.symbol.value] = 1;
    }
  }
  analysis::LexicalBinding CellStorageIdentity(const CellStorage& storage) {
    if (const auto* incoming = std::get_if<IncomingCell>(&storage))return {incoming->depth,incoming->slot};
    const auto& local = std::get<AllocatedCell>(storage);
    Require(evaluation_.cells && evaluation_.cells->environments,Error::kEvaluation);
    const auto& states = *evaluation_.cells->environments;
    Require(local.allocation.value < states.normal_after.size() &&
        states.normal_after[local.allocation.value].has_value(),Error::kEvaluation);
    // CellPlan proves the allocation/slot; this source binding consumes the
    // common success transition, never a guessed scope-entry allocation.
    return {*states.normal_after[local.allocation.value],local.slot};
  }
  // The cell whose deferred TDZ initialization is this exact first store.
  std::optional<CellId> DeferredStore(analysis::OpId id) const {
    if (!evaluation_.cells || id.value >= evaluation_.cells->cells.operations.size()) return {};
    const auto cell = evaluation_.cells->cells.operations[id.value];
    const auto& deferred = evaluation_.cells->deferred;
    if (!cell || cell->value >= deferred.size() || deferred[cell->value] != id) return {};
    return cell;
  }
  // `let x = value` at the original first store. A smaller source
  // scope needs the independent private activation/enclosure proof.
  void DeferredDeclaration(analysis::OpId id, CellId cell, StmtId site, const BlockStmt& block, StmtId owner) {
    Require(cell.value < deferred_blocks_.size() && deferred_blocks_[cell.value].has_value(), Error::kPlacement);
    {
      Require(deferred_scopes_ && id.value < graph_.ops.size(), Error::kPlacement);
      const auto expected = std::get<CellScopeId>(deferred_scopes_->cells[cell.value]);
      const auto at = deferred_scopes_->blocks[graph_.ops[id.value].block.value];
      Require(at == expected, Error::kPlacement);
      if (!deferred_scope_blocks_[expected.value]) deferred_scope_blocks_[expected.value] = owner;
      Require(deferred_scope_blocks_[expected.value] == owner, Error::kPlacement);
    }
    LocationScope witness(*this, At(id)); location_.statement = site;
    const auto& statement = tree_.statements[site.value];
    const auto* declaration = std::get_if<DeclarationStmt>(&statement.statement);
    Require(declaration && declaration->initializer && declaration->symbol.value < tree_.symbols.size() &&
        statement.origin.value == graph_.ops[id.value].origin.value, Error::kPlacement);
    const auto symbol = declaration->symbol;
    const auto& binding = tree_.symbols[symbol.value];
    Require(binding.kind == BindingKind::kLocal && binding.scope == block.scope &&
        binding.declaration == DeclarationKind::kLet && !binding.temporary &&
        !declared_[symbol.value], Error::kSnapshot);
    auto& actual = flow_.cells[cell.value];
    Require(!actual, Error::kPlacement);
    declared_[symbol.value] = 1;
    actual = symbol;
    const auto& storage = evaluation_.cells->cells.cells[cell.value].storage;
    const auto* local = std::get_if<AllocatedCell>(&storage);
    Require(local, Error::kPlacement);
    flow_.cell_bindings[cell.value] = {CellStorageIdentity(storage), symbol, binding.scope, site,
                                      OriginalCellActivation{local->allocation, {}}};
    flow_.expressions[id.value] = *declaration->initializer;
  }
  void CellDeclarations(analysis::OpId allocation, const BlockStmt& block, std::uint32_t& child, StmtId owner) {
    Require(bool(evaluation_.cells), Error::kEvaluation);
    if (!analysis::IsValueOperation<analysis::ValueEnvironmentPush>(graph_.ops[allocation.value].operation)) return;
    const auto& cells = evaluation_.cells->cells.cells;
    auto cell = std::lower_bound(cells.begin(), cells.end(), allocation,
        [&](const Cell& item, analysis::OpId site) {
          const auto* local = std::get_if<AllocatedCell>(&item.storage);
          return local && local->allocation < site;
        });
    std::optional<StmtId> activation;
    for (; cell != cells.end(); ++cell) {
      const auto* local = std::get_if<AllocatedCell>(&cell->storage);
      if (!local || local->allocation != allocation) break;
      const auto index = static_cast<std::size_t>(cell - cells.begin());
      if (carried_ && carried_->cells[index]) continue;
      if (index < evaluation_.cells->deferred.size() && evaluation_.cells->deferred[index]) {
        // No declaration here: its first store directly in this same block
        // statement declares it (DeferredDeclaration) and binds its symbol.
        Require(!flow_.cells[index], Error::kPlacement);
        if (deferred_blocks_.empty()) ScratchArray(deferred_blocks_, cells.size());
        Require(!deferred_blocks_[index], Error::kPlacement);
        deferred_blocks_[index] = owner;
        continue;
      }
      Require(child < block.child_count, Error::kSequence);
      const auto site=sequences_.Child(block.first_child + child++);
      if(!activation)activation=site;
      const auto& statement = tree_.statements[site.value];
      const auto* declaration = std::get_if<DeclarationStmt>(&statement.statement);
      Require(declaration && !declaration->initializer &&
          statement.origin.value == graph_.ops[allocation.value].origin.value, Error::kPlacement);
      const auto symbol = declaration->symbol;
      const auto& binding = tree_.symbols[symbol.value];
      Require(binding.kind == BindingKind::kLocal && binding.scope == block.scope &&
          binding.declaration == DeclarationKind::kLet && !binding.temporary &&
          !declared_[symbol.value], Error::kSnapshot);
      declared_[symbol.value] = 1;
      auto& actual = flow_.cells[static_cast<std::size_t>(cell - cells.begin())];
      Require(!actual, Error::kPlacement);
      actual = symbol;
      flow_.cell_bindings[static_cast<std::size_t>(cell-cells.begin())]={CellStorageIdentity(cell->storage),symbol,binding.scope,site,OriginalCellActivation{allocation,*activation}};
    }
    if (carried_) for (const auto cell : carried_->SeedCells(allocation)) {
      Require(child < block.child_count && carry_pending_[cell.value], Error::kSequence);
      const auto site = sequences_.Child(block.first_child + child++);
      const auto pending = *carry_pending_[cell.value];
      Require(VerifyCarriedSeed(tree_, site, pending, {graph_.ops[allocation.value].origin.value}),
          Error::kPlacement);
      const auto reset = std::get<ExpressionStmt>(tree_.statements[site.value].statement).expression;
      carry_pending_uses_[reset.value] = 1;
      assigned_[pending.value] = 1;
      Require(next_carry_seed_ < flow_.carried_seeds.size(), Error::kPlacement);
      flow_.carried_seeds[next_carry_seed_++] = {cell, allocation, site};
    }
  }
  std::uint32_t CarriedDeclarations(LoopId loop, StmtId statement, StmtId body) {
    if (!carried_) return 0;
    const auto& block = sequences_.Block(body);
    std::uint32_t ordinal = 0;
    for (const auto cell : carried_->LoopCells(loop)) {
      Require(ordinal < block.child_count && carry_pending_[cell.value] &&
          next_carry_declaration_ < flow_.carried_declarations.size(), Error::kPlacement);
      const auto site = sequences_.Child(block.first_child + ordinal);
      const auto* declaration = std::get_if<DeclarationStmt>(&tree_.statements[site.value].statement);
      Require(declaration && !flow_.cells[cell.value], Error::kPlacement);
      const auto symbol = declaration->symbol;
      const auto pending = *carry_pending_[cell.value];
      Require(VerifyCarriedDeclaration(tree_, statement, ordinal, site, symbol, pending) &&
          !declared_[symbol.value], Error::kPlacement);
      carry_pending_uses_[declaration->initializer->value] = 1;
      declared_[symbol.value] = 1;
      flow_.cells[cell.value] = symbol;
      const auto& storage = evaluation_.cells->cells.cells[cell.value].storage;
      flow_.cell_bindings[cell.value] = {CellStorageIdentity(storage), symbol, block.scope, site, {}};
      flow_.carried_declarations[next_carry_declaration_++] = {cell, pending, statement, site, ordinal++};
    }
    return ordinal;
  }
  void CarriedTransports() {
    if (!carried_) return;
    for (const auto& family : carried_->families) {
      for (const auto& transfer : family.transfers) {
        const auto id = transfer.restore_op;
        LocationScope witness(*this, At(id));
        const auto& access = carried_->operations[id.value];
        Require(access && access->kind == CarriedAccessKind::kRestore, Error::kPlacement);
        const auto cell = access->cell.value;
        const auto snapshot = flow_.expressions[transfer.snapshot_op.value];
        const auto restored = flow_.expressions[id.value];
        Require(snapshot && restored && flow_.cells[cell] && carry_pending_[cell], Error::kPlacement);
        Require(VerifyCarriedSlotStateValue(tree_, *flow_.cells[cell], *snapshot,
            {graph_.ops[transfer.snapshot_op.value].origin.value}) &&
            CarriedRestoreInput(tree_, *restored, *carry_pending_[cell],
                {graph_.ops[id.value].origin.value}), Error::kPlacement);
        carry_pending_uses_[restored->value] = 1;
      }
    }
  }
  void ExpressionScopes() {
    if (!exceptions_) return;
    bool needed = ArrayInitializations(evaluation_) != nullptr;
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      needed |= (evaluation_.operations[i].kind == EvaluationKind::kPhiInput ||
          ((!original_prefixes_.empty() && original_prefixes_[i]) ||
           (i < evaluation_.phase_prefixes.size() && evaluation_.phase_prefixes[i]))) && OrderedEvaluation(graph_.ops[i]);
    }
    if (evaluation_.literals) for (const auto& object : evaluation_.literals->objects) {
      needed |= object.form == LiteralForm::kExpression &&
          graph_.ops[object.allocation.value].exceptional == analysis::ExceptionalCompletion::kImpossible;
    }
    if (!needed) return;
    // Reuse the independently traversed AST scopes and original try mapping.
    // Memoize nearest protected/handler scope once, not a parent walk per field.
    PhaseArena local_rows;
    std::pmr::vector<std::optional<analysis::CatchScope>> scopes{&local_rows};
    std::pmr::vector<std::uint8_t> resolved{&local_rows};
    std::pmr::vector<ScopeId> path{&local_rows};
    // Propagate cleanup ownership through lexical arms in the same walk.
    // A nested try or catch stops inheritance at its independent seed.
    auto retained = sequences_.RetainedBoundaries();
    scopes.resize(tree_.scopes.size()); resolved.resize(tree_.scopes.size());
    path.resize(tree_.scopes.size());
    const auto seed = [&](ScopeId scope, analysis::TryId region, analysis::CatchPart part) {
      Require(!resolved[scope.value], Error::kControl);
      scopes[scope.value] = analysis::CatchScope{region, part}; resolved[scope.value] = 1;
    };
    for (std::size_t r = 0; r < flow_.tries.size(); ++r) {
      if (exceptions_->regions.layout.regions[r].inactive ||
          (enumeration_ && enumeration_->forwarded_regions[r]) ||
          (iteration_ && (exceptions_->control.region_roles[r]==ExceptionRegionRole::kProtocolOwned || exceptions_->control.region_roles[r]==ExceptionRegionRole::kForwardedTry))) continue;
      Require(flow_.tries[r].has_value(), Error::kControl);
      const auto& syntax = std::get<TryStmt>(tree_.statements[flow_.tries[r]->value].statement);
      Require(syntax.handler.has_value(), Error::kControl);
      const analysis::TryId region{static_cast<std::uint32_t>(r)};
      seed(sequences_.Block(syntax.body).scope, region, analysis::CatchPart::kProtected);
      seed(sequences_.Block(syntax.handler->body).scope, region, analysis::CatchPart::kHandler);
    }
    for (std::size_t s = 0; s < scopes.size(); ++s) {
      if (resolved[s]) continue;
      std::size_t count = 0;
      std::optional<ScopeId> cursor{ScopeId{static_cast<std::uint32_t>(s)}};
      while (cursor && !resolved[cursor->value]) {
        Require(count < path.size(), Error::kControl);
        path[count++] = *cursor; cursor = tree_.scopes[cursor->value].parent;
      }
      const auto parent = cursor ? scopes[cursor->value] : std::nullopt;
      while (count) {
        const auto scope = path[--count];
        if (!retained.empty() && !retained[scope.value] && tree_.scopes[scope.value].parent)
          retained[scope.value] = retained[tree_.scopes[scope.value].parent->value];
        scopes[scope.value] = parent; resolved[scope.value] = 1;
      }
    }
    std::pmr::vector<std::optional<analysis::CatchScope>> retained_parents{&local_rows};
    const auto removed = [&](analysis::TryId region) {
      return (enumeration_ && enumeration_->forwarded_regions[region.value]) ||
          (iteration_ && exceptions_->control.region_roles[region.value] != ExceptionRegionRole::kOrdinaryTry);
    };
    if (iteration_ || enumeration_) {
      retained_parents.resize(exceptions_->regions.layout.regions.size());
      for(const auto r:exceptions_->regions.layout.source_order) {
        auto parent=exceptions_->control.ForwardedScope(exceptions_->regions.layout.regions[r.value].parent);
        if (parent && removed(parent->region)) parent=retained_parents[parent->region.value];
        retained_parents[r.value]=parent;
      }
    }
    const auto check = [&](analysis::OpId operation, ExprId expression) {
      const auto& op = graph_.ops[operation.value];
      auto expected = exceptions_->ExpressionCatchScope(graph_, operation);
      if (expected && removed(expected->region)) expected=retained_parents[expected->region.value];
      const auto syntax_scope = expression_scopes_[expression.value];
      const auto& actual = scopes[syntax_scope.value];
      const bool same = expected.has_value() == actual.has_value() &&
          (!expected || (expected->region == actual->region && expected->part == actual->part));
      if (same || sequences_.RetainedProtection(operation, syntax_scope, expected)) return;
      if (!retained.empty() && retained[syntax_scope.value] &&
          sequences_.RetainedProtection(operation, *retained[syntax_scope.value], expected)) return;
      // An allocation without a language exception still owns an ordered
      // action and fresh identity. The evaluation checks prove those facts
      // separately. It has no language exception to send to either handler.
      if (kSourceResourceFailures == ResourceFailureScope::kExcluded &&
          op.normal == analysis::LanguageEffect::kAllocation &&
          op.before_throw == analysis::LanguageEffect::kNone &&
          op.exceptional == analysis::ExceptionalCompletion::kImpossible) return;
      // The evaluation verifier owns occurrence and order. A proved
      // initialized lexical read has no exception to route, whether
      // used directly or by a selected arm. Guarded reads stay protected.
      if (analysis::IsValueOperation<analysis::ValueLexicalLoad>(op.operation) &&
          CanElideEvaluation(graph_, evaluation_, operation)) return;
      LocationScope witness(*this, At(operation));
      Require(false, Error::kPlacement);
    };
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto kind = evaluation_.operations[i].kind;
      const bool phase_prefix = i < evaluation_.phase_prefixes.size() && evaluation_.phase_prefixes[i];
      if ((kind == EvaluationKind::kPhiInput || kind == EvaluationKind::kInline ||
          (!original_prefixes_.empty() && original_prefixes_[i]) || phase_prefix) &&
          OrderedEvaluation(graph_.ops[i])) {
        const analysis::OpId id{static_cast<std::uint32_t>(i)};
        const auto expression = flow_.expressions[i];
        Require(expression.has_value(), Error::kPlacement);
        check(id, *expression);
        if (phase_prefix && GuardedInput(evaluation_, id)) {
          const auto guard = EvaluationThrowSite(evaluation_, id);
          Require(flow_.expressions[guard.value] == expression, Error::kPlacement);
          check(guard, *expression);
        }
      }
    }
    if (!evaluation_.literals) return;
    if (const auto* arrays = ArrayInitializations(evaluation_)) for (const auto& array : arrays->arrays) {
      check(array.allocation, *flow_.expressions[array.allocation.value]);
      for (std::uint32_t i = 0; i < array.count; ++i) {
        const auto& step = arrays->steps[array.first + i];
        if (step.kind == ArrayStepKind::kSpread || step.kind == ArrayStepKind::kOffsetSpread) check(step.operation, *flow_.expressions[step.operation.value]);
      }
    }
    for (const auto& object : evaluation_.literals->objects) {
      if (object.form != LiteralForm::kExpression) continue;
      check(object.allocation, *flow_.expressions[object.allocation.value]);
      for (std::size_t d = object.first; d < std::size_t(object.first) + object.count; ++d) {
        const auto id = evaluation_.literals->definitions[d];
        const auto property = flow_.Initializer(id);
        Require(property.has_value(), Error::kPlacement);
        check(id, tree_.properties[property->value].value);
      }
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (evaluation_.operations[i].kind == EvaluationKind::kNestedLiteral) {
        const analysis::OpId id{static_cast<std::uint32_t>(i)};
        check(id, *flow_.expressions[i]);
        if (CheckedReadPlacement(evaluation_, id) == CheckedReadOwner::kLiteral) {
          const auto guard = EvaluationThrowSite(evaluation_, id);
          Require(flow_.expressions[guard.value] == flow_.expressions[i], Error::kPlacement);
          check(guard, *flow_.expressions[i]);
        }
      }
    }
    for (const auto& module : evaluation_.modules) {
      if (NestedLiteralUse(evaluation_, module.pair.read) && module.pair.guard)
        check(*module.pair.guard, *flow_.expressions[module.pair.guard->value]);
    }
  }
  void Arrays() {
    std::size_t arrays_seen = 0, elements_seen = 0;
    // Structure verification has already matched these signature arrays to
    // their immutable initializer evidence. The working body omits them.
    if (const auto& signature = tree_.parameter_expressions) {
      for (const auto& use : signature->Buffers()) {
        Require(use.operation.value < signature->Input().ops.size() &&
            use.buffer < signature->BufferData().size(), Error::kPlacement);
        if (!analysis::IsValueOperation<analysis::ValueArrayAllocation>(
                signature->Input().ops[use.operation.value].operation)) continue;
        ++arrays_seen;
        elements_seen += signature->BufferData()[use.buffer].values.size();
      }
      std::optional<analysis::OpId> last_array;
      for (const auto& definition : signature->Certificate().literal_definitions) {
        Require(definition.allocation.value < signature->Input().ops.size(), Error::kPlacement);
        const auto* array = std::get_if<analysis::ValueArrayAllocation>(
            &signature->Input().ops[definition.allocation.value].operation);
        if (!array) continue;
        ++elements_seen;
        if (!array->literal && last_array != definition.allocation) ++arrays_seen;
        last_array = definition.allocation;
      }
    }
    if (const auto* proof = ArrayInitializations(evaluation_)) for (const auto& array : proof->arrays) {
      const auto expression = flow_.expressions[array.allocation.value];
      Require(expression.has_value(), Error::kPlacement);
      const auto* syntax = std::get_if<ArrayExpr>(&tree_.expressions[expression->value].expression);
      Require(syntax && syntax->buffered == array.buffered && syntax->elements.count >= array.buffered &&
          syntax->trailing_elisions == array.trailing_elisions, Error::kPlacement);
      ++arrays_seen; std::uint32_t next = array.buffered;
      for (std::uint32_t i = 0; i < array.buffered; ++i) {
        const auto id = tree_.arguments[syntax->elements.first + i];
        const auto& node = tree_.expressions[id.value];
        const auto* element = std::get_if<ArrayElement>(&node.expression);
        Require(element && !element->elisions_before && std::holds_alternative<ArrayValueElement>(element->element) &&
            node.origin.value == graph_.ops[array.allocation.value].origin.value, Error::kPlacement);
      }
      for (std::uint32_t i = 0; i < array.count; ++i) {
        const auto& step = proof->steps[array.first + i];
        if (!step.value) continue;
        Require(next < syntax->elements.count && flow_.expressions[step.operation.value] ==
            tree_.arguments[syntax->elements.first + next], Error::kPlacement);
        const auto& node = tree_.expressions[tree_.arguments[syntax->elements.first + next++].value];
        const auto* element = std::get_if<ArrayElement>(&node.expression);
        Require(element && element->elisions_before == step.elisions_before &&
            node.origin.value == graph_.ops[step.operation.value].origin.value &&
            element->spread_start.has_value() == (step.kind == ArrayStepKind::kOffsetSpread) &&
            (step.kind == ArrayStepKind::kSpread || step.kind == ArrayStepKind::kOffsetSpread ? std::holds_alternative<ArraySpreadElement>(element->element) :
                std::holds_alternative<ArrayValueElement>(element->element)), Error::kPlacement);
      }
      Require(next == syntax->elements.count, Error::kPlacement); elements_seen += next;
    }
    for (const auto& node : tree_.expressions) {
      if (std::holds_alternative<ArrayExpr>(node.expression)) { Require(arrays_seen != 0, Error::kPlacement); --arrays_seen; }
      if (std::holds_alternative<ArrayElement>(node.expression)) { Require(elements_seen != 0, Error::kPlacement); --elements_seen; }
    }
    Require(arrays_seen == 0 && elements_seen == 0, Error::kPlacement);
  }
  void Objects() {
    std::vector<std::uint8_t> descriptor_objects;
    std::size_t count = IndexObjectMemberPlacements(graph_, evaluation_, tree_, flow_, descriptor_objects);
    if (const auto& signature = tree_.parameter_expressions) {
      // The signature verifier owns the moved object definitions and pool
      // entries. Their operations no longer exist in the working body.
      for (const auto& definition : signature->Certificate().literal_definitions) {
        Require(definition.allocation.value < signature->Input().ops.size(), Error::kPlacement);
        count += analysis::IsValueOperation<analysis::ValueObjectAllocation>(
            signature->Input().ops[definition.allocation.value].operation);
      }
      for (const auto& use : signature->Buffers()) {
        Require(use.operation.value < signature->Input().ops.size() &&
            use.buffer < signature->BufferData().size(), Error::kPlacement);
        if (analysis::IsValueOperation<analysis::ValueObjectAllocation>(
                signature->Input().ops[use.operation.value].operation))
          count += signature->BufferData()[use.buffer].values.size();
      }
    }
    for (std::size_t i = 0; i < flow_.carried_accesses.size(); ++i) {
      const auto& access = flow_.carried_accesses[i];
      if (!access || (access->kind != CarriedAccessKind::kStore && !access->pending)) continue;
      LocationScope witness(*this, At(analysis::OpId{static_cast<std::uint32_t>(i)}));
      const auto expression = flow_.expressions[i];
      if (access->kind == CarriedAccessKind::kLoad &&
          evaluation_.operations[i].kind == EvaluationKind::kElidedPure) {
        Require(!expression, Error::kPlacement);
        continue;
      }
      const auto state = access->pending ? carry_pending_[access->cell.value] : flow_.cells[access->cell.value];
      Require(expression && state, Error::kPlacement);
      if (access->kind == CarriedAccessKind::kLoad) {
        const auto& node = tree_.expressions[expression->value];
        const auto* member = std::get_if<MemberExpr>(&node.expression);
        const auto* key = member ? std::get_if<NameId>(&member->key) : nullptr;
        const auto read = key ? VerifyCarriedSlotRead(tree_, {*state, *key}, *expression,
            {graph_.ops[i].origin.value}) : std::nullopt;
        Require(read.has_value(), Error::kPlacement);
        carry_pending_uses_[read->state.value] = 1;
        continue;
      }
      Require(access->kind == CarriedAccessKind::kStore, Error::kPlacement);
      const auto& consumers = evaluation_.assignment_consumers;
      const auto result = i < consumers.size() && consumers[i]
          ? CarriedStoreResult::kValue : CarriedStoreResult::kDiscarded;
      const auto& storage = evaluation_.cells->cells.cells[access->cell.value].storage;
      const auto key = std::holds_alternative<IncomingCell>(storage)
          ? std::optional{incoming_carriers_->value_key} : std::nullopt;
      const auto store = InspectCarriedSlotStore(tree_, *state, *expression,
          {graph_.ops[i].origin.value}, result, key);
      Require(store && !flow_.defined_properties[store->property.value], Error::kPlacement);
      if (access->pending) carry_pending_uses_[store->syntax.write.value] = 1;
      flow_.defined_properties[store->property.value] = 1;
      ++count;
    }
    PhaseArena local_rows;
    std::pmr::vector<std::uint8_t> grouped{&local_rows};
    grouped.resize(graph_.ops.size());
    if (evaluation_.literals) for (const auto& object : evaluation_.literals->objects) {
      if (object.form == LiteralForm::kStatements &&
          (evaluation_.logical_objects.empty() || !evaluation_.logical_objects[object.allocation.value]) &&
          !ArrayOwnsStagedObject(*evaluation_.literals, object)) continue;
      const auto expression = flow_.expressions[object.allocation.value];
      Require(expression.has_value(), Error::kPlacement);
      const auto* syntax = std::get_if<ObjectExpr>(&tree_.expressions[expression->value].expression);
      Require(syntax && syntax->properties.count >= object.count, Error::kPlacement);
      const auto* allocation = std::get_if<analysis::ValueObjectAllocation>(&graph_.ops[object.allocation.value].operation);
      Require(syntax->kind == (allocation ? AggregateKind::kObject : AggregateKind::kArray), Error::kPlacement);
      const auto* array = std::get_if<analysis::ValueArrayAllocation>(&graph_.ops[object.allocation.value].operation);
      Require((allocation && allocation->literal) || (array && array->literal) || syntax->buffered == 0, Error::kPlacement);
      Require(!grouped[object.allocation.value], Error::kPlacement);
      grouped[object.allocation.value] = 1;
      std::uint32_t next = syntax->properties.first;
      for (std::uint32_t i = 0; i < object.count; ++i) {
        const auto id = evaluation_.literals->definitions[object.first + i];
        const auto actual = flow_.Initializer(id);
        // Exact, unique placements in increasing property order preserve every
        // own-definition RHS evaluation, including nested allocation identity.
        Require(actual && actual->value >= next &&
            actual->value < syntax->properties.first + syntax->properties.count, Error::kPlacement);
        next = actual->value + 1;
        Require(tree_.properties[actual->value].origin.value == graph_.ops[id.value].origin.value, Error::kPlacement);
        const auto fields = LiteralSelectionsForField(evaluation_, id);
        if(id.value<evaluation_.literal_fields.fields.size() || !fields.empty()) {
          const auto range = id.value < evaluation_.literal_fields.fields.size() ?
              evaluation_.literal_fields.fields[id.value] : LiteralFieldRange{};
          const auto property_value=tree_.properties[actual->value].value;
          const auto unstaged=StageValue(property_value);
          auto value=unstaged;
          for(std::size_t p=0;p<range.count;++p){
            const auto root=evaluation_.literal_fields.prefixes[range.first+p];
            const auto& node=tree_.expressions[value.value];const auto* sequence=std::get_if<SequenceExpr>(&node.expression);
            Require(sequence&&node.origin.value==graph_.ops[id.value].origin.value,Error::kSequence);
            if(analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[root.value].operation)) {
              const auto* assignment=std::get_if<AssignmentExpr>(&tree_.expressions[sequence->left.value].expression);
              Require(assignment&&flow_.expressions[root.value]==assignment->value,Error::kPlacement);
              const auto* target=std::get_if<SymbolTarget>(&assignment->target);
              const auto index=logical_branches_[root.value];Require(target&&index,Error::kPlacement);
              const auto merged=logicals_[*index].merged;
              Require(flow_.phis[merged.value]==target->symbol,Error::kSnapshot);
            } else RootExpression(root,sequence->left);
            value=sequence->right;
          }
          for (const auto& field : fields) {
            const auto& node = tree_.expressions[value.value];
            const auto* sequence = std::get_if<SequenceExpr>(&node.expression);
            Require(sequence && node.origin.value == graph_.ops[id.value].origin.value, Error::kSequence);
            DiscardedFieldExpression(field.selection, sequence->left);
            value = sequence->right;
          }
          if(range.count || !fields.empty()) {
            // The prefix has its own verified operations. Consumers of the
            // field operand need the value it yields, preserving provenance.
            if(flow_.staged_values.empty())flow_.staged_values.resize(tree_.expressions.size());
            Require(!flow_.staged_values[unstaged.value],Error::kPlacement);
            flow_.staged_values[unstaged.value]=StageValue(value);
            if (unstaged != property_value)
              flow_.staged_values[property_value.value]=flow_.staged_values[unstaged.value];
          }
        }
      }
      const bool descriptor = !descriptor_objects.empty() && descriptor_objects[object.allocation.value];
      for (std::uint32_t p = syntax->buffered; !descriptor && p < syntax->properties.count; ++p) {
        Require(flow_.defined_properties[syntax->properties.first + p], Error::kPlacement);
      }
      if (!descriptor) count += syntax->properties.count;
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      if (op.life == analysis::ValueLife::kLive &&
          analysis::IsValueOperation<analysis::ValueIterResult>(op.operation)) {
        Require(flow_.expressions[i].has_value(), Error::kPlacement);
        const auto* object = std::get_if<ObjectExpr>(&tree_.expressions[flow_.expressions[i]->value].expression);
        Require(object && object->kind == AggregateKind::kObject && object->buffered == 0 &&
            object->properties.count == IterResultConstant::kProperties, Error::kPlacement);
        for (std::uint32_t p = 0; p < object->properties.count; ++p) {
          const auto index = object->properties.first + p;
          Require(!flow_.defined_properties[index] &&
              tree_.properties[index].origin.value == op.origin.value, Error::kPlacement);
        }
        count += object->properties.count;
        continue;
      }
      if (op.life == analysis::ValueLife::kLive &&
          PrivateLiteralStep(graph_, evaluation_, {static_cast<std::uint32_t>(i)})) {
        // The assignment owns two properties, not a second allocation
        // operation. Check the window before counting either occurrence.
        Require(flow_.expressions[i].has_value(), Error::kPlacement);
        const auto* step = std::get_if<AssignmentExpr>(&tree_.expressions[flow_.expressions[i]->value].expression);
        Require(step && std::holds_alternative<SymbolTarget>(step->target), Error::kPlacement);
        const auto& rhs = tree_.expressions[step->value.value];
        const auto* object = std::get_if<ObjectExpr>(&rhs.expression);
        Require(object && object->kind == AggregateKind::kObject && !object->buffered &&
            rhs.origin.value == op.origin.value && object->properties.count == 2, Error::kPlacement);
        for (std::uint32_t p = 0; p < object->properties.count; ++p) {
          const auto index = object->properties.first + p;
          Require(!flow_.defined_properties[index] && tree_.properties[index].origin == rhs.origin,
              Error::kPlacement);
        }
        count += object->properties.count;
        continue;
      }
      if (ArrayLiteralFor(evaluation_, {static_cast<std::uint32_t>(i)})) continue;
      if (!descriptor_objects.empty() && descriptor_objects[i]) continue;
      const auto* allocation = std::get_if<analysis::ValueObjectAllocation>(&op.operation);
      const auto* array = std::get_if<analysis::ValueArrayAllocation>(&op.operation);
      if (op.life != analysis::ValueLife::kLive || !((allocation && allocation->literal) || (array && array->literal))) continue;
      Require(flow_.expressions[i].has_value(), Error::kPlacement);
      const auto* object = std::get_if<ObjectExpr>(&tree_.expressions[flow_.expressions[i]->value].expression);
      Require(object && object->kind == (array ? AggregateKind::kArray : AggregateKind::kObject), Error::kPlacement);
      const auto prefix = object->buffered;
      flow_.buffered_properties[i] = prefix;
      if (!grouped[i]) {
        Require(object->properties.count == prefix, Error::kPlacement);
        count += prefix;
      }
      for (std::uint32_t p = 0; p < prefix; ++p) {
        const auto index = object->properties.first + p;
        if (flow_.defined_properties[index]) { Require(grouped[i], Error::kPlacement); continue; }
        const auto& property = tree_.properties[index];
        Require(property.origin.value == op.origin.value &&
            tree_.expressions[property.value.value].origin == property.origin, Error::kPlacement);
      }
    }
    Require(count == tree_.properties.size(), Error::kPlacement);
  }
  void VerifyIterationPayload(const ForOfExitPayload& expected, ExprId id) {
    Require(id.value<tree_.expressions.size(),Error::kPlacement);
    if(const auto* v=std::get_if<analysis::ValueId>(&expected)) {
      auto value=evaluation_.aliases.empty()?*v:evaluation_.aliases[v->value];
      // A move inside a for-of close event carries its source through.
      for(;;) {
        const auto* moved=std::get_if<analysis::OpResult>(&graph_.values[value.value].origin);
        if(!moved || evaluation_.operations[moved->op.value].kind!=EvaluationKind::kForOfEvent ||
            !analysis::IsValueOperation<analysis::ValueCopy>(graph_.ops[moved->op.value].operation))break;
        const auto& source=graph_.uses[graph_.ops[moved->op.value].first_use.value].operand;
        if(const auto* next=std::get_if<analysis::ValueId>(&source)){value=*next;continue;}
        const auto* literal=std::get_if<TreeLiteral>(&tree_.expressions[id.value].expression);
        Require(literal && SameLiteral(*literal,source),Error::kPlacement);return;
      }
      Require(MatchesTreeValue(graph_, tree_, flow_, value, tree_.expressions[id.value].expression), Error::kPlacement);
      return;
    }
    const auto* literal=std::get_if<TreeLiteral>(&tree_.expressions[id.value].expression);Require(literal,Error::kPlacement);
    Require(std::holds_alternative<ForOfUndefined>(expected) && std::holds_alternative<UndefinedLiteral>(*literal),Error::kPlacement);
  }
  void Iteration(analysis::OpId id,const BlockStmt& block,std::uint32_t& child,bool commit) {
    const auto member=*evaluation_.for_of->operations[id.value];const auto i=member.protocol.value;
    Require(iteration_statements_[i].has_value(),Error::kPlacement);const auto statement=*iteration_statements_[i];
    const auto& syntax=std::get<ForOfStmt>(tree_.statements[statement.value].statement);const auto& view=iteration_->loops[i];
    if(member.role==ForOfRole::kAcquisition) {
      Require(syntax.binding==ForOfBinding::kAssignment && tree_.statements[statement.value].origin.value==graph_.ops[id.value].origin.value,Error::kPlacement);
      const auto& symbol=tree_.symbols[syntax.target.value];
      Require(symbol.kind==BindingKind::kCompilerTemporary && symbol.declaration==DeclarationKind::kLet && symbol.scope==tree_.body_scope && symbol.temporary==TemporaryReason::kEnumerationKey && declared_[syntax.target.value] && !assigned_[syntax.target.value],Error::kSnapshot);
      assigned_[syntax.target.value]=1;flow_.snapshots[evaluation_.for_of->identity.loops[i].value.value]=syntax.target;
      iteration_scopes_[i]=NativeActivation(block.scope);flow_.for_of->statements[i]=statement;
      if(view.loop){Require(!loops_[view.loop->value],Error::kControl);loops_[view.loop->value]=statement;}
      else Require(iteration_->single_pass && std::holds_alternative<SinglePassIteratorScope>(view.scope),Error::kControl);
      flow_.expressions[id.value]=syntax.iterable;edges_->Stage(id,block,child);
    }
    if(member.role==ForOfRole::kDecision && commit)edges_->Consume(view.success,block,child);
  }
  void VerifyIterationInputs() {
    // The control traversal can visit a try's continuation before its body.
    // Check each iterable once the actual snapshot and edge bindings are
    // complete. The existing loop index supplies the same original use.
    const auto& loops = evaluation_.for_of->identity.loops;
    for (std::size_t i = 0; i < loops.size(); ++i) {
      const auto acquisition = loops[i].acquisition;
      LocationScope witness(*this, At(acquisition));
      location_.statement = iteration_statements_[i];
      const auto expression = flow_.expressions[acquisition.value];
      const auto use = iteration_->loops[i].iterable;
      const auto operand = ResolveEvaluationOperand(evaluation_, graph_.uses[use.value].operand);
      const auto* value = std::get_if<analysis::ValueId>(&operand);
      Require(expression && value, Error::kPlacement);
      VerifyIterationPayload(ForOfExitPayload{*value}, *expression);
    }
  }
  StmtId IterationBreakTarget(std::uint32_t i, ControlId transfer) const {
    Require(iteration_statements_[i].has_value(), Error::kControl);
    if (const auto route = iteration_->exit_copies.Transfer(transfer))
      return flow_.for_of->break_scopes[*route];
    return flow_.for_of->exhaustion_scopes[i].value_or(*iteration_statements_[i]);
  }
  StmtId LoopBreakTarget(LoopId loop, StmtId fallback) const {
    if (enumeration_) if (const auto native = enumeration_->wrappers[loop.value])
      return flow_.enumerations[*native].exhaustion_scope.value_or(fallback);
    return fallback;
  }
  void IterationLoop(std::uint32_t i, ControlId control, ControlId body,
      const BlockStmt& block, std::uint32_t& child, std::size_t& pending) {
    Require(iteration_statements_[i] && iteration_scopes_[i]==NativeActivation(block.scope) &&
        child<block.child_count, Error::kSequence);
    const auto statement = *iteration_statements_[i];
    const auto& node = tree_.statements[statement.value];
    const auto* syntax = std::get_if<ForOfStmt>(&node.statement);
    Require(syntax, Error::kSequence);
    const auto& loop = iteration_->loops[i];
    const auto next = sequences_.Child(block.first_child+child++);
    const auto& exits = iteration_->exit_copies;
    const auto first = exits.First(i), end = exits.First(i + 1);
    if (first != end || !exits.Exhaustion(i).empty() ||
        (!loop.exhaustion_only && edges_->HasCopies(loop.exhausted))) {
      flow_.for_of->exhaustion_scopes[i] = next;
      const auto nested = [&](StmtId id, ScopeId parent) -> const BlockStmt& {
        const auto& scope = sequences_.Block(id);
        Require(tree_.statements[id.value].origin == node.origin && scope.child_count &&
            tree_.scopes[scope.scope.value].parent == parent, Error::kSequence);
        return scope;
      };
      const auto* scope = &nested(next, block.scope);
      for (auto r = end; r > first;) {
        const auto inner = sequences_.Child(scope->first_child);
        flow_.for_of->break_scopes[--r] = inner;
        scope = &nested(inner, scope->scope);
      }
      Require(sequences_.Child(scope->first_child) == statement, Error::kSequence);
      std::uint32_t copy = 1;
      edges_->Consume(loop.exhausted, *scope, copy);
      for (const auto& step : exits.Exhaustion(i)) {
        if (const auto* edge = std::get_if<analysis::EdgeId>(&step)) {
          edges_->Consume(*edge, *scope, copy, true);
        } else {
          const auto id = std::get<analysis::OpId>(step);
          LocationScope witness(*this, At(id));
          Require(copy < scope->child_count && !flow_.statements[id.value], Error::kSequence);
          const auto statement = sequences_.Child(scope->first_child + copy++);
          const auto& root = tree_.statements[statement.value];
          Require(root.origin.value == graph_.ops[id.value].origin.value, Error::kPlacement);
          flow_.statements[id.value] = statement;
          RootStatement(id, root.statement);
        }
      }
      for (auto r = first; r < end; ++r) {
        if (r == first || !exits.routes[r - 1].resume) {
          Require(copy < scope->child_count, Error::kSequence);
          const auto skip = sequences_.Child(scope->first_child + copy++);
          const auto& skip_node = tree_.statements[skip.value];
          const auto* jump = std::get_if<BreakStmt>(&skip_node.statement);
          Require(jump && jump->target == next && skip_node.origin == node.origin, Error::kSequence);
          flow_.for_of->exit_skips[r] = skip;
        }
        Require(copy == scope->child_count, Error::kSequence);
        scope = &sequences_.Block(r + 1 == end ? next : flow_.for_of->break_scopes[r + 1]);
        copy = 1;
        edges_->Consume(exits.routes[r].edge, *scope, copy);
        if (const auto& continuation = exits.routes[r].resume) {
          Require(copy < scope->child_count, Error::kSequence);
          const auto resume = sequences_.Child(scope->first_child + copy++);
          const auto& syntax = tree_.statements[resume.value];
          Require(syntax.origin == node.origin, Error::kPlacement);
          if (const auto* label = std::get_if<ForwardScopeId>(&*continuation)) {
            const auto* next = std::get_if<BreakStmt>(&syntax.statement);
            Require(next && regions_[label->value] && next->target == *regions_[label->value], Error::kControl);
          } else {
            const auto& jump = std::get<ForOfLoopResume>(*continuation);
            Require(loops_[jump.loop.value].has_value(), Error::kControl);
            if (jump.kind == LoopTransferKind::kContinue) {
              const auto* next = std::get_if<ContinueStmt>(&syntax.statement);
              Require(next && next->target == *loops_[jump.loop.value], Error::kControl);
            } else {
              const auto* next = std::get_if<BreakStmt>(&syntax.statement);
              Require(next && next->target == LoopBreakTarget(jump.loop, *loops_[jump.loop.value]), Error::kControl);
            }
          }
        }
      }
      Require(copy == scope->child_count, Error::kSequence);
    } else {
      Require(next==statement, Error::kSequence);
      edges_->Consume(loop.exhausted,block,child);
    }
    const auto offset=control.value-flow_.first_control.value;
    flow_.controls[offset]=node.origin;
    flow_.control_statements[offset]=statement;
    flow_.for_of->controls[offset] = EnumerationControl::kLoop;
    Require(pending<tasks_.size(),Error::kResourceLimit);
    tasks_[pending++]={body,syntax->body,0};
  }
  void RecordNativeExhaustion(const ControlNode& decision, analysis::EdgeId edge,
      std::span<std::optional<EnumerationControl>> controls) {
    Require(decision.arms && edge.value < graph_.edges.size(), Error::kControl);
    const auto kind = graph_.edges[edge.value].kind;
    Require(kind == analysis::FlowEdgeKind::kTaken || kind == analysis::FlowEdgeKind::kFallthrough,
        Error::kControl);
    const auto direct = kind == analysis::FlowEdgeKind::kTaken ? decision.arms->taken : decision.arms->fallthrough;
    // An adjacent successor falls through to next in a forward layout.
    // Its placed original edge must still be exactly the exhaustion edge.
    const auto arm = direct ? direct : control_.forward_regions ? decision.next : std::nullopt;
    if (!arm) return;
    const auto& synthetic = control_.nodes[arm->value].synthetic;
    const auto* transfer = std::get_if<LoopTransfer>(&synthetic);
    const auto* label = std::get_if<RegionTransfer>(&synthetic);
    if (!transfer && !label) return;
    // The native loop takes the exhausted arm implicitly. Verify the
    // projected arc and landing before giving its transfer to exhaustion.
    const auto* source = transfer ? std::get_if<analysis::EdgeId>(&transfer->source)
                                  : std::get_if<analysis::EdgeId>(&label->source);
    if (!source && label && !direct) return;
    Require(source && source->value < exceptions_->control.arcs.size(), Error::kControl);
    if (exceptions_->control.arcs[source->value].edge != edge) {
      Require(!direct, Error::kControl);
      return;
    }
    if (label) {
      Require(source->value < control_.edges.size() && control_.forward_regions &&
          label->scope.value < control_.forward_regions->regions.size(), Error::kControl);
      const auto& placement = control_.edges[source->value];
      const auto branch = kind == analysis::FlowEdgeKind::kTaken ? EdgePlacement::kTaken : EdgePlacement::kFallthrough;
      Require(placement.owner == ControlId{decision.block.value} && placement.placement == branch,
          Error::kControl);
      const auto& scope = control_.forward_regions->regions[label->scope.value];
      const auto landing = scope.target ? ExceptionNodeBlock(*exceptions_, {scope.target->value}) : std::nullopt;
      Require(landing == graph_.edges[edge.value].target, Error::kControl);
    }
    Require(arm->value >= flow_.first_control.value && arm->value - flow_.first_control.value < controls.size(),
        Error::kControl);
    auto& owner = controls[arm->value - flow_.first_control.value];
    Require(!owner, Error::kControl);
    owner = EnumerationControl::kExhausted;
  }
  void AccountForwardedHandlerControls() {
    if (!control_.forward_regions) return;
    const auto& units = exceptions_->control.units;
    for (auto i = flow_.first_control.value; i < control_.nodes.size(); ++i) {
      const auto& node = control_.nodes[i];
      if (!std::holds_alternative<RegionControl>(node.synthetic) &&
          !std::holds_alternative<RegionTransfer>(node.synthetic)) continue;
      Require(node.block.value < units.size(), Error::kControl);
      const auto* phase = std::get_if<PhaseControlUnit>(&units[node.block.value]);
      if (!phase || !enumeration_->forwarded_blocks[phase->block.value]) continue;
      // The verified same-payload handler owns these original phases;
      // its stackifier scaffolding has no separate source event.
      if (flow_.inactive_controls.empty()) flow_.inactive_controls.resize(flow_.controls.size());
      flow_.inactive_controls[i - flow_.first_control.value] = 1;
    }
  }
  void EnumerationLoop(std::uint32_t i, const BlockStmt& block, std::uint32_t& child,
      std::size_t& pending, std::optional<ControlId> body) {
    Require(enumeration_statements_[i].has_value(), Error::kControl);
    const auto statement = *enumeration_statements_[i];
    const auto& syntax = std::get<ForInStmt>(tree_.statements[statement.value].statement);
    const auto& placement = enumeration_->loops[i];
    Require(child < block.child_count && enumeration_scopes_[i] == NativeActivation(block.scope), Error::kSequence);
    const auto next = sequences_.Child(block.first_child + child++);
    const auto exhausted = evaluation_.for_in->loops[i].done_edge;
    if (placement.NeedsExhaustionScope(edges_->HasCopies(exhausted))) {
      const auto& scope = sequences_.Block(next);
      Require(tree_.statements[next.value].origin == tree_.statements[statement.value].origin &&
          tree_.scopes[scope.scope.value].parent == block.scope && scope.child_count &&
          sequences_.Child(scope.first_child) == statement, Error::kSequence);
      flow_.enumerations[i].exhaustion_scope = next;
      std::uint32_t after = 1;
      edges_->Consume(exhausted, scope, after);
      if (placement.exhaustion) {
        Require(pending < tasks_.size(), Error::kResourceLimit);
        tasks_[pending++] = {*placement.exhaustion, next, after};
      } else Require(after == scope.child_count, Error::kSequence);
    } else {
      Require(next == statement, Error::kSequence);
      edges_->Consume(exhausted, block, child);
    }
    auto statement_body = syntax.body;
    std::uint32_t body_child = 0;
    if (!placement.loop) {
      const auto& wrapper = sequences_.Block(syntax.body);
      Require(wrapper.child_count == 2, Error::kSequence);
      statement_body = sequences_.Child(wrapper.first_child);
      const auto terminal = sequences_.Child(wrapper.first_child + 1);
      const auto& statement_node = tree_.statements[terminal.value];
      const auto* stop = std::get_if<BreakStmt>(&statement_node.statement);
      const auto& protocol = evaluation_.for_in->loops[i];
      const auto& traversed = sequences_.Block(statement_body);
      Require(stop && stop->target == flow_.enumerations[i].exhaustion_scope.value_or(statement) &&
          statement_node.origin.value == graph_.ops[protocol.decision.value].origin.value &&
          tree_.scopes[traversed.scope.value].parent == wrapper.scope, Error::kSequence);
      flow_.enumerations[i].single_pass_break = terminal;
      edges_->Consume(protocol.body_edge, traversed, body_child);
    }
    if (body) {
      Require(pending < tasks_.size(), Error::kResourceLimit);
      tasks_[pending++] = {*body, statement_body, body_child};
    } else {
      Require(body_child == sequences_.Block(statement_body).child_count, Error::kSequence);
    }
  }
  void Enumeration(analysis::OpId id, const BlockStmt& block, std::uint32_t& child, bool commit) {
    const auto member = *evaluation_.for_in->operations[id.value];
    const auto& protocol = evaluation_.for_in->loops[member.loop];
    const auto& event = evaluation_.for_in_events->loops[member.loop];
    const auto statement = *enumeration_statements_[member.loop];
    const auto& syntax = std::get<ForInStmt>(tree_.statements[statement.value].statement);
    if (id == protocol.acquisition) {
      Require(syntax.binding == ForInBinding::kAssignment &&
          tree_.statements[statement.value].origin.value == graph_.ops[id.value].origin.value, Error::kSequence);
      const auto key = syntax.key; const auto& symbol = tree_.symbols[key.value];
      Require(symbol.kind == BindingKind::kCompilerTemporary && symbol.declaration == DeclarationKind::kLet &&
          symbol.scope == tree_.body_scope && symbol.temporary == TemporaryReason::kEnumerationKey &&
          declared_[key.value] && !assigned_[key.value], Error::kSnapshot);
      assigned_[key.value] = 1; enumeration_scopes_[member.loop] = NativeActivation(block.scope);
      flow_.enumerations[member.loop] = {event, statement, syntax.object, key, block.scope,
          enumeration_->loops[member.loop].acquisition, event.key.success, event.key.exhausted};
      const auto loop = enumeration_->loops[member.loop].loop;
      if (loop) { Require(!loops_[loop->value], Error::kControl); loops_[loop->value] = statement; }
      // Stage is still checked at the original acquisition, not at the loop's
      // header or a body call. Forwarding never invents catch snapshots.
      edges_->Stage(id, block, child);
    }
    if (member.role == ForInRole::kDecision && commit && enumeration_->loops[member.loop].loop)
      edges_->Consume(event.key.success, block, child);
  }
  void Operations(std::optional<ControlId> cursor,TreeRegion region,const ControlNode& node,
      const analysis::WorkBlock& source,std::optional<analysis::OpId> predicate,
      std::uint32_t first,std::uint32_t count,std::uint32_t& child,std::size_t& pending,
      bool& switched,std::optional<ControlId>& switch_follow) {
    const auto& block=sequences_.Block(region.block);
        for (std::uint32_t i = first; i < count; ++i) {
          const analysis::OpId id = predicate.value_or(analysis::OpId{source.first_op.value + i});
          LocationScope witness(*this, At(id)); location_.statement = region.block;
          const auto& op = graph_.ops[id.value];
          const bool native_class_store = evaluation_.class_projection.sendable_allocation &&
              evaluation_.operations[id.value].kind == EvaluationKind::kMemberProjection &&
              std::holds_alternative<analysis::SendableStore>(op.operation);
          if (iteration_ && iteration_->exit_copies.ExhaustionRoot(id)) continue;
          if(iteration_ && evaluation_.operations[id.value].kind==EvaluationKind::kForOfEvent) {
            Iteration(id,block,child,predicate.has_value());continue;
          }
          if (enumeration_ && evaluation_.operations[id.value].kind == EvaluationKind::kForInEvent) {
            Enumeration(id, block, child, predicate.has_value()); continue;
          }
          if (exceptions_ && !predicate && analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
            Require((evaluation_.operations[id.value].kind == EvaluationKind::kRoot ||
                evaluation_.operations[id.value].kind == EvaluationKind::kLogicalValue) && source.edge_count == 1 && !edges_->HasCopies(source.first_edge), Error::kControl);
            continue;
          }
          if (exceptions_ && op.life == analysis::ValueLife::kLive)
            edges_->Stage(id, block, child);
          if (op.life != analysis::ValueLife::kLive || RetainedLiteralAllocation(evaluation_, id) ||
              RetainedLiteralStatement(id, block, child) ||
              evaluation_.argument_prefixes.Owns(id) ||
              LiteralSelectionRoot(evaluation_, id) ||
              (LiteralFieldPrefix(evaluation_, id) && !analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) ||
              (!original_prefixes_.empty() && original_prefixes_[id.value]) ||
              (id.value < evaluation_.phase_prefixes.size() && evaluation_.phase_prefixes[id.value]) ||
              evaluation_.operations[id.value].kind == EvaluationKind::kInline ||
              evaluation_.operations[id.value].kind == EvaluationKind::kPredicateSnapshot ||
              evaluation_.operations[id.value].kind == EvaluationKind::kPhiInput ||
              evaluation_.operations[id.value].kind == EvaluationKind::kLogicalLeft ||
              evaluation_.operations[id.value].kind == EvaluationKind::kNestedLiteral ||
              evaluation_.operations[id.value].kind == EvaluationKind::kInitializer ||
              (evaluation_.operations[id.value].kind == EvaluationKind::kTemplateConstruction ||
               (evaluation_.operations[id.value].kind == EvaluationKind::kMemberProjection && !native_class_store)) ||
              evaluation_.operations[id.value].kind == EvaluationKind::kModuleGuard || GuardedInput(evaluation_, id) ||
              (evaluation_.operations[id.value].kind == EvaluationKind::kGuardedCellRead &&
               (CheckedReadPlacement(evaluation_, *GuardedPeer(evaluation_, id)) != CheckedReadOwner::kRoot ||
                OwnedExpressionPrefix(*GuardedPeer(evaluation_, id))))) continue;
          const auto& placement = tree_.operations[*placements_[id.value]].node;
          if (evaluation_.operations[id.value].kind == EvaluationKind::kConcurrentNotification || IsReceiverGuard(tree_, id) || evaluation_.operations[id.value].kind == EvaluationKind::kCellGuard || IsAbsentHeritageTransport(graph_, evaluation_, op) ||
              evaluation_.operations[id.value].kind == EvaluationKind::kModulePrologue || native_class_store ||
              analysis::IsValueOperation<analysis::ValueJump>(op.operation) || IsEnvironmentState(op.operation) ||
              evaluation_.operations[id.value].kind == EvaluationKind::kElidedPure || evaluation_.operations[id.value].kind == EvaluationKind::kPostfixUpdate || evaluation_.operations[id.value].kind == EvaluationKind::kCellUpdate ||
              evaluation_.operations[id.value].kind == EvaluationKind::kAlias || evaluation_.operations[id.value].kind == EvaluationKind::kArrayCursor) {
            const auto* anchor = std::get_if<AnchorId>(&placement);
            Require(anchor != nullptr, Error::kPlacement);
            const auto* boundary = std::get_if<BlockBoundary>(&sequences_.Anchor(*anchor));
            Require(boundary && boundary->block == region.block && boundary->index == child, Error::kSequence);
            if (IsEnvironmentState(op.operation)) CellDeclarations(id, block, child, region.block);
            continue;
          }
          if (evaluation_.operations[id.value].kind == EvaluationKind::kLogicalValue) {
            Require(!logical_branches_.empty() && logical_branches_[id.value], Error::kPlacement);
            LogicalValue(logicals_[*logical_branches_[id.value]], region.block, child);
            continue;
          }
          if (LiteralFieldPrefix(evaluation_,id) && analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
            Require(!logical_branches_.empty()&&logical_branches_[id.value]&&flow_.expressions[id.value],Error::kPlacement);
            LogicalAssignment(logicals_[*logical_branches_[id.value]],*flow_.expressions[id.value],region.block,child);continue;
          }
          if (const auto* selection = FindLiteralFieldSelection(evaluation_, id)) {
            Require(flow_.expressions[id.value].has_value(), Error::kPlacement);
            DiscardedControl(*selection, node, region.block, child); continue;
          }
          if(control_.switches && cursor->value<switch_entries_.size() && switch_entries_[cursor->value] && analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
            const auto r=*switch_entries_[cursor->value];Switch(r,region.block,child,pending);
            switched = true;
            switch_follow = SwitchContinuation(control_, control_.switches->regions[r]);
            continue;
          }
          Require(child < block.child_count, Error::kSequence);
          const auto statement = sequences_.Child(block.first_child + child++);
          flow_.statements[id.value] = statement;
          const auto& syntax = tree_.statements[statement.value].statement;
          if (analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
            Require(std::get_if<StmtId>(&placement) && std::get<StmtId>(placement) == statement, Error::kPlacement);
            if (!logical_branches_.empty() && logical_branches_[id.value] &&
                std::holds_alternative<ExpressionStmt>(syntax)) {
              LogicalBranch(logicals_[*logical_branches_[id.value]], statement, region.block, child - 1);
              continue;
            }
            if (node.decision && std::holds_alternative<BlockStmt>(syntax)) {
              StatementDecision(node, statement, pending); continue;
            }
            const auto* branch = std::get_if<IfStmt>(&syntax);
            Require(branch && node.arms, Error::kControl);
            if (pending_guards_ && GuardChain(node, *branch, region.block, child - 1, pending)) continue;
            if (node.decision) {
              Decision(node, *branch, region.block, child - 1, pending); continue;
            }
            flow_.expressions[id.value] = branch->condition;
            const TreeOriginId origin{op.origin.value};
            if (!node.arms->taken && node.arms->fallthrough && !branch->alternate) {
              // Derive polarity from actual arm ownership, not a builder flag.
              // The omitted original taken edge must have no phi assignments.
              std::uint32_t empty = 0;
              edges_->Consume(source.first_edge, BlockStmt{}, empty);
              flow_.branch_polarity[id.value] = BranchPolarity::kFallthrough;
              Arm(node.arms->fallthrough, branch->consequent, origin,
                  analysis::EdgeId{source.first_edge.value + 1}, pending);
              continue;
            }
            Arm(node.arms->taken, branch->consequent, origin, source.first_edge, pending);
            const analysis::EdgeId fallthrough{source.first_edge.value + 1};
            if (node.arms->fallthrough || branch->alternate) {
              Require(branch->alternate.has_value(), Error::kControl);
              Arm(node.arms->fallthrough, *branch->alternate, origin, fallthrough, pending);
            } else {
              // An omitted alternate is only legal if this edge has no copy
              // statements. Consume against an empty sequence to prove that.
              std::uint32_t empty = 0;
              edges_->Consume(fallthrough, BlockStmt{}, empty);
            }
          } else if (analysis::IsValueOperation<analysis::ValueDebugger>(op.operation)) {
            Require(std::get_if<StmtId>(&placement) && std::get<StmtId>(placement) == statement, Error::kPlacement);
            Require(std::holds_alternative<DebuggerStmt>(syntax), Error::kPlacement);
          } else if (const auto* completion = std::get_if<analysis::ValueReturn>(&op.operation)) {
            Require(std::get_if<StmtId>(&placement) && std::get<StmtId>(placement) == statement, Error::kPlacement);
            const auto* returned = std::get_if<ReturnStmt>(&syntax);
            Require(returned && returned->value, Error::kPlacement);
            const bool implicit = tree_.derived_protocol && std::ranges::binary_search(
                tree_.derived_protocol->implicit_returns, id);
            Require(returned->implicit_receiver == implicit, Error::kPlacement);
            Require(returned->without_await == (tree_.callable == CallableKind::kAsyncGenerator &&
                completion->direct_undefined), Error::kPlacement);
            flow_.expressions[id.value] = *returned->value;
          } else if (const auto deferred = DeferredStore(id); deferred && std::holds_alternative<StmtId>(placement)) {
            Require(std::get<StmtId>(placement) == statement, Error::kPlacement);
            DeferredDeclaration(id, *deferred, statement, block, region.block);
          } else if ((analysis::IsValueOperation<analysis::ValueModuleWrite>(op.operation) ||
                      std::holds_alternative<analysis::SendableStore>(op.operation)) &&
                     std::holds_alternative<StmtId>(placement)) {
            Require(std::get<StmtId>(placement) == statement && region.block == tree_.body, Error::kPlacement);
            const auto* declaration = std::get_if<DeclarationStmt>(&syntax);
            const auto form = std::holds_alternative<analysis::SendableStore>(op.operation)
                ? DeclarationForm::kSendableFunction : DeclarationForm::kVariable;
            Require(declaration && declaration->initializer && !declared_[declaration->symbol.value] &&
                tree_.symbols[declaration->symbol.value].kind == BindingKind::kLocal &&
                declaration->form == form, Error::kPlacement);
            declared_[declaration->symbol.value] = 1;
            flow_.expressions[id.value] = *declaration->initializer;
          } else if (analysis::IsValueOperation<analysis::ValueThrow>(op.operation)) {
            Require(std::get_if<StmtId>(&placement) && std::get<StmtId>(placement) == statement, Error::kPlacement);
            const auto* thrown = std::get_if<ThrowStmt>(&syntax);
            Require(thrown != nullptr, Error::kPlacement);
            flow_.expressions[id.value] = thrown->value;
          } else {
            const auto owner = evaluation_.operations[id.value].kind == EvaluationKind::kGuardedCellRead
                ? *GuardedPeer(evaluation_, id) : id;
            RootStatement(owner, syntax);
          }
        }
  }
  void RootStatement(analysis::OpId id, const TreeStatement& syntax) {
    const auto* expression = std::get_if<ExpressionStmt>(&syntax);
    Require(expression != nullptr, Error::kSequence);
    RootExpression(id, expression->expression);
  }
  ScopeId NativeActivation(ScopeId scope) const {
    return native_activations_.empty() ? scope : native_activations_[scope.value].value_or(scope);
  }
  void InheritNativeActivation(ScopeId scope, ScopeId parent) {
    if (!enumeration_ && !iteration_) return;
    if (native_activations_.empty()) ScratchArray(native_activations_, tree_.scopes.size());
    Require(scope.value < native_activations_.size() && !native_activations_[scope.value] &&
        tree_.scopes[scope.value].parent == parent, Error::kControl);
    native_activations_[scope.value] = NativeActivation(parent);
  }
  bool Region(ControlId id, TreeRegion task, std::optional<ControlId> following,
      std::uint32_t& child, std::size_t& pending) {
    const auto parent = task.block;
    const auto& block=sequences_.Block(parent);const auto& control=control_.nodes[id.value];
    Require(control_.forward_regions != nullptr,Error::kControl);
    if(const auto* wrapper=std::get_if<RegionControl>(&control.synthetic); !exceptions_ && wrapper &&
        control_.forward_regions->regions[wrapper->scope.value].prefix && !forward_prefixes_[control.block.value]) {
      const auto& source=graph_.blocks[control.block.value];
      const auto count=ForwardPrefixLength(graph_,control.block);forward_prefixes_[control.block.value]=count;
      bool switched=false;std::optional<ControlId> follow;const ControlId original{control.block.value};
      Operations(original,{original,parent,0},control_.nodes[original.value],source,{},0,count,child,pending,switched,follow);
      Require(!switched,Error::kControl);
    }
    Require(child<block.child_count,Error::kSequence);
    const auto statement=sequences_.Child(block.first_child+child++);
    const auto& syntax=tree_.statements[statement.value];const auto& node=control_.nodes[id.value];
    Require(id.value>=flow_.first_control.value && syntax.origin.value<tree_.origins.size(),Error::kControl);
    const auto offset=id.value-flow_.first_control.value;
    Require(flow_.inactive_controls.empty() || !flow_.inactive_controls[offset], Error::kControl);
    flow_.controls[offset]=syntax.origin;flow_.control_statements[offset]=statement;
    const auto& origin=tree_.origins[syntax.origin.value];
    if(const auto* wrapper=std::get_if<RegionControl>(&node.synthetic)) {
      const auto& region=control_.forward_regions->regions[wrapper->scope.value];
      const auto* source=std::get_if<RegionOrigin>(&origin);
      const auto target = region.target ? std::optional{ControlId{region.target->value}} : std::nullopt;
      Require(std::holds_alternative<BlockStmt>(syntax.statement) && source && source->entry==ControlId{node.block.value} &&
          source->target==target && !regions_[wrapper->scope.value],Error::kPlacement);
      regions_[wrapper->scope.value]=statement;
      const bool resume = (enumeration_ || iteration_) && following && following != task.stop;
      InheritNativeActivation(sequences_.Block(statement).scope, sequences_.TryParent(statement, block.scope));
      if (resume) {
        Require(pending < tasks_.size(), Error::kResourceLimit);
        tasks_[pending++] = {*following, parent, child, task.stop, task.end_child};
      }
      Require(pending<tasks_.size(),Error::kResourceLimit);tasks_[pending++]={region.body,statement,0};return resume;
    }
    const auto& transfer=std::get<RegionTransfer>(node.synthetic);
    const auto* jump=std::get_if<BreakStmt>(&syntax.statement);
    const auto route = iteration_ ? iteration_->exit_copies.Transfer(id) : std::nullopt;
    const auto target = route ? std::optional{flow_.for_of->break_scopes[*route]} : regions_[transfer.scope.value];
    Require(jump && target && jump->target == *target, Error::kControl);
    const auto expected = RegionTransferOrigin(control_, id, transfer, exceptions_, iteration_ ? &*iteration_ : nullptr);
    Require(expected.has_value(), Error::kPlacement);
    if(const auto* edge=std::get_if<EdgeOrigin>(&*expected)) {
      const auto* source=std::get_if<EdgeOrigin>(&origin);Require(source && source->edge==edge->edge,Error::kPlacement);
    }else if(const auto* original=std::get_if<BlockExitOrigin>(&*expected)) {
      const auto* source=std::get_if<BlockExitOrigin>(&origin);
      Require(source && source->block==original->block,Error::kPlacement);
    }else if(const auto* owner=std::get_if<TryOrigin>(&*expected)) {
      const auto* source=std::get_if<TryOrigin>(&origin);
      Require(source && source->region==owner->region,Error::kPlacement);
    }else {
      const auto* source=std::get_if<LoopOrigin>(&origin);
      Require(source && source->header==std::get<LoopOrigin>(*expected).header,Error::kPlacement);
    }
    return false;
  }
  void Loop(ControlId id, const BlockStmt& block, std::uint32_t& child,
      std::size_t& pending) {
    Require(child < block.child_count, Error::kSequence);
    const auto statement = sequences_.Child(block.first_child + child++);
    const auto& syntax = tree_.statements[statement.value];
    const auto& node = control_.nodes[id.value];
    const auto first = exceptions_ ? exceptions_->control.units.size() : graph_.blocks.size();
    Require(id.value >= first && id.value - first < flow_.controls.size(), Error::kControl);
    flow_.controls[id.value - first] = syntax.origin;
    flow_.control_statements[id.value - first] = statement;
    if (const auto* wrapper = std::get_if<LoopControl>(&node.synthetic)) {
      const auto& loop = control_.loops[wrapper->loop.value];
      const auto* body = std::get_if<LoopStmt>(&syntax.statement);
      const auto* origin = std::get_if<LoopOrigin>(&tree_.origins[syntax.origin.value]);
      const auto header = exceptions_ ? ExceptionNodeBlock(*exceptions_, {loop.header.value}) :
          std::optional<analysis::WorkBlockId>{loop.header};
      Require(body && origin && header && origin->header == *header &&
          tree_.statements[body->body.value].origin == syntax.origin &&
          !loops_[wrapper->loop.value], Error::kControl);
      loops_[wrapper->loop.value] = statement;
      Require(pending < tasks_.size(), Error::kResourceLimit);
      const auto first_child = CarriedDeclarations(wrapper->loop, statement, body->body);
      tasks_[pending++] = {loop.body, body->body, first_child};
      return;
    }
    const auto& transfer = std::get<LoopTransfer>(node.synthetic);
    const auto target = loops_[transfer.loop.value];
    Require(target.has_value(), Error::kControl);
    const auto route = iteration_ ? iteration_->exit_copies.Transfer(id) : std::nullopt;
    if (route) {
      const auto* jump = std::get_if<BreakStmt>(&syntax.statement);
      Require(jump && jump->target == flow_.for_of->break_scopes[*route], Error::kControl);
    } else switch (transfer.kind) {
      case LoopTransferKind::kBreak: {
        const auto* jump = std::get_if<BreakStmt>(&syntax.statement);
        auto exit = *target;
        if (iteration_) if (const auto native = iteration_->wrappers[transfer.loop.value])
          exit = IterationBreakTarget(*native,id);
        Require(jump && jump->target == LoopBreakTarget(transfer.loop, exit), Error::kControl);
        break;
      }
      case LoopTransferKind::kContinue: {
        const auto* jump = std::get_if<ContinueStmt>(&syntax.statement);
        Require(jump && jump->target == *target, Error::kControl);
        break;
      }
    }
    const auto& origin = tree_.origins[syntax.origin.value];
    if (const auto* edge = std::get_if<analysis::EdgeId>(&transfer.source)) {
      auto expected = exceptions_ ? ExceptionArcOrigin(*exceptions_, {edge->value}) :
          std::optional<TreeOrigin>{EdgeOrigin{*edge}};
      if(!expected && iteration_ && edge->value<control_.edges.size()) {
        const auto owner=control_.edges[edge->value].owner;
        if(owner.value<iteration_->closes.size() && iteration_->closes[owner.value]) {
          expected=EdgeOrigin{iteration_->closes[owner.value]->edge};
          const auto& transfers=iteration_->close_stages.transfers;
          if (!transfers.empty() && transfers[owner.value]) {
            Require(!flow_.for_of->closes[owner.value], Error::kPlacement);
            flow_.for_of->closes[owner.value]=statement;
          }
        }
      }
      Require(expected.has_value(), Error::kPlacement);
      if (const auto* original = std::get_if<EdgeOrigin>(&*expected)) {
        const auto* source = std::get_if<EdgeOrigin>(&origin);
        Require(source && source->edge == original->edge, Error::kPlacement);
      } else {
        const auto* source = std::get_if<TryOrigin>(&origin);
        Require(source && source->region == std::get<TryOrigin>(*expected).region, Error::kPlacement);
      }
    } else {
      const auto* source = std::get_if<LoopOrigin>(&origin);
      const auto projected = control_.loops[std::get<LoopId>(transfer.source).value].header;
      const auto header = exceptions_ ? ExceptionNodeBlock(*exceptions_, {projected.value}) :
          std::optional<analysis::WorkBlockId>{projected};
      Require(source && header && source->header == *header,
          Error::kPlacement);
    }
  }
  void CheckBodyOrigin() {
    // Independently reconstruct the retained entry operation. A tombstone
    // prologue PC must not be presented as owning all remaining body syntax.
    std::optional<ControlId> cursor = control_.entry;
    while (cursor) {
      const auto& node = control_.nodes[cursor->value];
      if (exceptions_ && std::holds_alternative<std::monostate>(node.synthetic)) {
        const auto& unit = exceptions_->control.units[cursor->value];
        if (const auto* region = std::get_if<TryControlUnit>(&unit)) {
          cursor = exceptions_->control.regions[region->region.value]->body;
          continue;
        }
        Require(std::holds_alternative<PhaseControlUnit>(unit), Error::kPlacement);
      }
      if (std::holds_alternative<ControlForward>(node.synthetic)) { cursor = node.next; continue; }
      if(const auto* region=std::get_if<RegionControl>(&node.synthetic)) {
        cursor=control_.forward_regions->regions[region->scope.value].body;continue;
      }
      if (const auto* loop = std::get_if<LoopControl>(&node.synthetic)) {
        cursor = control_.loops[loop->loop.value].body;
        continue;
      }
      Require(std::holds_alternative<std::monostate>(node.synthetic), Error::kPlacement);
      const auto& block = graph_.blocks[SourceBlock(node).value];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const auto& op = graph_.ops[block.first_op.value + i];
        if (op.life == analysis::ValueLife::kLive &&
            evaluation_.operations[block.first_op.value + i].kind != EvaluationKind::kElidedPure && evaluation_.operations[block.first_op.value + i].kind != EvaluationKind::kPostfixUpdate && evaluation_.operations[block.first_op.value + i].kind != EvaluationKind::kCellUpdate &&
            evaluation_.operations[block.first_op.value + i].kind != EvaluationKind::kAlias) {
          Require(tree_.statements[tree_.body.value].origin.value == op.origin.value,
                  Error::kPlacement);
          return;
        }
      }
      Require(!node.arms, Error::kControl);
      cursor = node.next;
    }
    throw Error::kPlacement;
  }
  void IndexPlacements() {
    for (std::size_t i = 0; i < tree_.operations.size(); ++i) {
      const auto& placement = tree_.operations[i];
      LocationScope witness(*this, At(placement.operation));
      Require(placement.operation.value < graph_.ops.size(), Error::kPlacement);
      auto& entry = placements_[placement.operation.value];
      Require(!entry && graph_.ops[placement.operation.value].life == analysis::ValueLife::kLive, Error::kPlacement);
      entry = i;
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      LocationScope witness(*this, At(analysis::OpId{static_cast<std::uint32_t>(i)}));
      const auto& op = graph_.ops[i];
      if (op.life != analysis::ValueLife::kLive) continue;
      Require(placements_[i].has_value(), Error::kPlacement);
      const auto& placement = tree_.operations[*placements_[i]].node;
      if(iteration_)if(const auto member=evaluation_.for_of->operations[i]) {
        const auto l=member->protocol.value;const auto acquisition=evaluation_.for_of->identity.loops[l].acquisition;
        Require(placements_[acquisition.value].has_value(),Error::kPlacement);
        const auto* statement=std::get_if<StmtId>(&placement);
        const auto* owner=std::get_if<StmtId>(&tree_.operations[*placements_[acquisition.value]].node);
        Require(statement && owner && *statement==*owner && std::holds_alternative<ForOfStmt>(tree_.statements[owner->value].statement),Error::kPlacement);
        Require(!iteration_statements_[l] || iteration_statements_[l]==*owner,Error::kPlacement);
        iteration_statements_[l]=*owner;flow_.statements[i]=*owner;continue;
      }
      if (enumeration_) {
        const auto member = evaluation_.for_in->operations[i];
        const auto forwarded = enumeration_->forwarded_operations[i];
        if (member || forwarded) {
          const auto l = member ? member->loop : *forwarded;
          const auto acquisition = evaluation_.for_in->loops[l].acquisition;
          Require(placements_[acquisition.value].has_value(), Error::kPlacement);
          const auto* statement = std::get_if<StmtId>(&placement);
          const auto* owner = std::get_if<StmtId>(&tree_.operations[*placements_[acquisition.value]].node);
          Require(statement && owner && *statement == *owner &&
              std::holds_alternative<ForInStmt>(tree_.statements[owner->value].statement), Error::kPlacement);
          enumeration_statements_[l] = *owner; flow_.statements[i] = *owner;
          continue;
        }
      }
      // Class member installations retain a PC anchor, not an object-literal
      // PropertyId. Their class owner/body correspondence is checked separately.
      if (evaluation_.operations[i].kind == EvaluationKind::kCellGuard) {
        Require(evaluation_.cells && IsInitializedCellGuard(graph_, *evaluation_.cells,
            analysis::OpId{static_cast<std::uint32_t>(i)}) && std::holds_alternative<AnchorId>(placement), Error::kPlacement);
        continue;
      }
      if (IsReceiverGuard(tree_, analysis::OpId{static_cast<std::uint32_t>(i)})) {
        Require((tree_.callable == CallableKind::kDerivedConstructor ||
            (analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation) &&
             std::get<analysis::ValueSuperCheck>(op.operation).kind == analysis::SuperCheckKind::kRequireInitialized)) &&
            analysis::IsValueOperation<analysis::ValueSuperCheck>(op.operation) &&
            std::holds_alternative<AnchorId>(placement), Error::kPlacement);
        continue;
      }
      if ((evaluation_.operations[i].kind == EvaluationKind::kTemplateConstruction || evaluation_.operations[i].kind == EvaluationKind::kMemberProjection) ||
          evaluation_.operations[i].kind == EvaluationKind::kModulePrologue ||
          evaluation_.operations[i].kind == EvaluationKind::kArrayCursor) {
        Require(std::holds_alternative<AnchorId>(placement), Error::kPlacement);
        continue;
      }
      if (IsArrayInitialization(evaluation_, {static_cast<std::uint32_t>(i)})) {
        const auto* expression = std::get_if<ExprId>(&placement);
        Require(expression != nullptr, Error::kPlacement);
        flow_.expressions[i] = *expression; continue;
      }
      if (!IsReceiverField(graph_, op, evaluation_.aliases) && (!IsStagedLiteral(evaluation_.literals ? &*evaluation_.literals : nullptr, {static_cast<std::uint32_t>(i)}) || evaluation_.operations[i].kind == EvaluationKind::kInitializer) && IsLiteralDefinition(op.operation) && DynamicInstallation(graph_, op) == MemberInstallation::kNone) {
        const auto* property = std::get_if<PropertyId>(&placement);
        Require(property != nullptr, Error::kPlacement);
        Require(!flow_.defined_properties[property->value], Error::kPlacement);
        flow_.defined_properties[property->value] = 1;
        flow_.SetInitializer({static_cast<std::uint32_t>(i)}, *property);
        flow_.expressions[i] = tree_.properties[property->value].value;
      } else if ((analysis::IsValueOperation<analysis::ValueModuleWrite>(op.operation) ||
                  std::holds_alternative<analysis::SendableStore>(op.operation) ||
                  DeferredStore({static_cast<std::uint32_t>(i)})) &&
                 std::holds_alternative<StmtId>(placement)) {
        // Initializations own a declaration statement; updates own assignments.
      } else if (evaluation_.operations[i].kind == EvaluationKind::kLogicalValue ||
          FindLiteralFieldSelection(evaluation_, {static_cast<std::uint32_t>(i)}) ||
          decision_branches_[i] ||
          (!logical_branches_.empty() && logical_branches_[i] &&
           (logicals_[*logical_branches_[i]].parent || logicals_[*logical_branches_[i]].prefix_parent))) {
        const auto* expression = std::get_if<ExprId>(&placement);
        Require(expression != nullptr, Error::kPlacement); flow_.expressions[i] = *expression;
      } else if (evaluation_.operations[i].kind == EvaluationKind::kRoot &&
          analysis::IsValueOperation<analysis::ValueBranch>(op.operation) &&
          std::holds_alternative<ExprId>(placement) && !exceptions_ && SupportsGuardChains(control_) &&
          (logical_branches_.empty() || !logical_branches_[i])) {
        decision_branches_[i] = kPendingGuard;
        ++pending_guards_;
        flow_.expressions[i] = std::get<ExprId>(placement);
      } else if (exceptions_ && analysis::IsValueOperation<analysis::ValueBranch>(op.operation) &&
          !logical_branches_.empty() && logical_branches_[i] && std::holds_alternative<ExprId>(placement)) {
        // The decision walk must consume this retained phi assignment at its
        // exact prefix position. Merely indexing it does not prove execution.
        Require(evaluation_.operations[i].kind == EvaluationKind::kRoot, Error::kPlacement);
        flow_.expressions[i] = std::get<ExprId>(placement);
      } else if (evaluation_.operations[i].kind==EvaluationKind::kConcurrentNotification) {
        Require(std::holds_alternative<AnchorId>(placement),Error::kPlacement);
      } else if (analysis::IsValueOperation<analysis::ValueBranch>(op.operation) ||
          analysis::IsValueOperation<analysis::ValueDebugger>(op.operation) ||
          analysis::IsValueOperation<analysis::ValueThrow>(op.operation) ||
          analysis::IsValueOperation<analysis::ValueReturn>(op.operation)) {
        Require(std::holds_alternative<StmtId>(placement), Error::kPlacement);
      } else if (IsAbsentHeritageTransport(graph_, evaluation_, op) ||
              analysis::IsValueOperation<analysis::ValueJump>(op.operation) || IsEnvironmentState(op.operation) ||
          evaluation_.operations[i].kind == EvaluationKind::kElidedPure || evaluation_.operations[i].kind == EvaluationKind::kPostfixUpdate || evaluation_.operations[i].kind == EvaluationKind::kCellUpdate ||
          evaluation_.operations[i].kind == EvaluationKind::kAlias) {
        Require(std::holds_alternative<AnchorId>(placement), Error::kPlacement);
      } else {
        const auto* expression = std::get_if<ExprId>(&placement);
        Require(expression != nullptr, Error::kPlacement);
        flow_.expressions[i] = *expression;
      }
    }
  }
  std::uint32_t Declarations() {
    Require(tree_.hole.has_value() == NeedsHoleToken(evaluation_), Error::kSnapshot);
    if (tree_.hole) Require(tree_.hole->value < tree_.symbols.size(), Error::kSnapshot);
    const auto& block = sequences_.Block(tree_.body);
    std::uint32_t count = 0;
    std::size_t carried_cell = 0;
    const auto next_carried_cell = [&] {
      while (carried_ && carried_cell < carried_->cells.size() && !carried_->cells[carried_cell]) {
        ++carried_cell;
      }
    };
    while (count < block.child_count) {
      const auto id = sequences_.Child(block.first_child + count);
      const auto* declaration = std::get_if<DeclarationStmt>(&tree_.statements[id.value].statement);
      if (!declaration) break;
      const auto& symbol = tree_.symbols[declaration->symbol.value];
      if (symbol.kind == BindingKind::kLocal) break;
      if (tree_.hole == declaration->symbol) {
        Require(!flow_.hole_initializer && declaration->initializer && symbol.scope == tree_.body_scope &&
            symbol.kind == BindingKind::kCompilerTemporary && symbol.declaration == DeclarationKind::kConst &&
            symbol.temporary == TemporaryReason::kInternalSentinel &&
            std::holds_alternative<EmptyObjectExpr>(tree_.expressions[declaration->initializer->value].expression), Error::kSnapshot);
        const auto origin = tree_.expressions[declaration->initializer->value].origin;
        const auto* binding = std::get_if<BindingOrigin>(&tree_.origins[origin.value]);
        Require(binding && binding->symbol == declaration->symbol && tree_.statements[id.value].origin == origin,
            Error::kSnapshot);
        declared_[declaration->symbol.value] = assigned_[declaration->symbol.value] = 1;
        flow_.hole_initializer = declaration->initializer;
        ++count; continue;
      }
      Require(symbol.kind == BindingKind::kCompilerTemporary && symbol.scope == tree_.body_scope &&
              symbol.declaration == DeclarationKind::kLet && symbol.temporary &&
              !declaration->initializer && !declared_[declaration->symbol.value], Error::kSnapshot);
      if (symbol.temporary == TemporaryReason::kEnvironmentCarry) {
        next_carried_cell();
        Require(carried_ && carried_cell < carry_pending_.size() &&
            VerifyCarriedPending(tree_, id, declaration->symbol), Error::kPlacement);
        carry_pending_[carried_cell++] = declaration->symbol;
      }
      declared_[declaration->symbol.value] = 1;
      ++count;
    }
    next_carried_cell();
    Require(!carried_ || carried_cell == carry_pending_.size(), Error::kPlacement);
    Require(!tree_.hole || flow_.hole_initializer.has_value(), Error::kSnapshot);
    // Locals are consumed only at their checked environment allocations.
    for (const auto& symbol : tree_.symbols) {
      Require(
          symbol.kind == BindingKind::kParameter ||
              symbol.kind == BindingKind::kCompilerTemporary ||
              symbol.kind == BindingKind::kLocal ||
              symbol.kind == BindingKind::kCapture ||
              symbol.kind == BindingKind::kModule ||
              symbol.kind == BindingKind::kFunctionSelf ||
              (tree_.class_scope && symbol.kind == BindingKind::kClassInner) ||
              (exceptions_ && symbol.kind == BindingKind::kCatchParameter),
          Error::kSnapshot);
    }
    return count;
  }
  void NumericUpdates() {
    bool any = false;
    for (const auto& node : tree_.expressions) {
      any |= std::holds_alternative<UpdateExpr>(node.expression);
    }
    if (!any) return;
    PhaseArena local_rows;
    std::pmr::vector<std::optional<ExprId>> saves{&local_rows}, updates{&local_rows}, publications{&local_rows};
    std::pmr::vector<std::uint8_t> published{&local_rows};
    saves.resize(tree_.symbols.size());
    updates.resize(tree_.symbols.size());
    publications.resize(tree_.symbols.size());
    published.resize(tree_.symbols.size());
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (!NumericScratch(graph_, evaluation_, {static_cast<std::uint32_t>(i)})) continue;
      Require(flow_.expressions[i].has_value(), Error::kSnapshot);
      const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[flow_.expressions[i]->value].expression);
      Require(sequence, Error::kSnapshot);
      const auto* save = std::get_if<AssignmentExpr>(&tree_.expressions[sequence->left.value].expression);
      const auto* update = std::get_if<UpdateExpr>(&tree_.expressions[sequence->right.value].expression);
      const auto* target = save ? std::get_if<SymbolTarget>(&save->target) : nullptr;
      Require(target && update && target->symbol == update->symbol, Error::kSnapshot);
      const auto symbol = target->symbol;
      const auto& binding = tree_.symbols[symbol.value];
      const bool result_owned = flow_.snapshots[i] == symbol;
      Require(binding.kind == BindingKind::kCompilerTemporary && binding.scope == tree_.body_scope &&
          binding.declaration == DeclarationKind::kLet && declared_[symbol.value] &&
          !updates[symbol.value], Error::kSnapshot);
      if (result_owned) {
        // RootExpression reconstructs the actual publication and producer
        // identity. Original operand/availability checks forbid pre-Commit
        // reads. No partial conversion state can become a lexical capture.
        Require(assigned_[symbol.value] && binding.temporary == evaluation_.operations[i].temporary,
            Error::kSnapshot);
        publications[symbol.value] = flow_.expressions[i];
      } else {
        Require(binding.temporary == TemporaryReason::kNumericUpdate && !assigned_[symbol.value], Error::kSnapshot);
        assigned_[symbol.value] = 1;
      }
      saves[symbol.value] = sequence->left; updates[symbol.value] = sequence->right;
    }
    // `i++` as a value: the inc reads the scratch its ToNumeric's `$u++`
    // incremented. Tree operands place each such read after that update.
    std::pmr::vector<std::uint8_t> postfix{&local_rows};
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (evaluation_.operations[i].kind != EvaluationKind::kPostfixUpdate) continue;
      const auto source = PostfixSource(graph_, evaluation_, {static_cast<std::uint32_t>(i)});
      Require(source && flow_.expressions[source->value] && !flow_.snapshots[source->value], Error::kSnapshot);
      const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[flow_.expressions[source->value]->value].expression);
      const auto* save = sequence ? std::get_if<AssignmentExpr>(&tree_.expressions[sequence->left.value].expression) : nullptr;
      const auto* target = save ? std::get_if<SymbolTarget>(&save->target) : nullptr;
      Require(target && saves[target->symbol.value] == sequence->left, Error::kSnapshot);
      const auto& update = std::get<UpdateExpr>(tree_.expressions[sequence->right.value].expression);
      const bool decrement = std::get<analysis::ValueUnary>(graph_.ops[i].operation).op == analysis::UnaryOperator::kDecrement;
      Require(update.result == UpdateResult::kPostfix &&
          (update.direction == UpdateDirection::kDecrement) == decrement, Error::kSnapshot);
      if (postfix.empty()) postfix.resize(tree_.symbols.size());
      postfix[target->symbol.value] = 1;
    }
    // Native `x++` on a captured binding: exactly the absorbed conversion's
    // expression updates exactly that load/store cell's binding.
    std::pmr::vector<std::optional<SymbolId>> natives{&local_rows};
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto cell = AbsorbedCellPostfix(graph_, evaluation_, {static_cast<std::uint32_t>(i)});
      if (!cell) continue;
      const auto id = evaluation_.cells->cells.operations[cell->load.value];
      Require(id && id->value < flow_.cells.size() && flow_.cells[id->value] && flow_.expressions[i], Error::kSnapshot);
      const auto* update = std::get_if<UpdateExpr>(&tree_.expressions[flow_.expressions[i]->value].expression);
      const bool decrement = std::get<analysis::ValueUnary>(graph_.ops[cell->update.value].operation).op ==
          analysis::UnaryOperator::kDecrement;
      Require(update && update->symbol == *flow_.cells[id->value] && update->result == UpdateResult::kPostfix &&
          (update->direction == UpdateDirection::kDecrement) == decrement, Error::kSnapshot);
      if (natives.empty()) natives.resize(tree_.expressions.size());
      Require(!natives[flow_.expressions[i]->value], Error::kSnapshot);
      natives[flow_.expressions[i]->value] = update->symbol;
    }
    // Check actual writes/captures, independently of allocation decisions.
    // Shared storage permits only this operation's save/update/publication;
    // its later SSA reads remain subject to the common operand proof.
    if (!flow_.postfix_values.empty()) {
      std::pmr::vector<std::uint8_t> permitted{&local_rows};
      permitted.resize(tree_.expressions.size());
      for (const auto& site : flow_.postfix_values) {
        const auto& binding = tree_.symbols[site.binding.value];
        Require(binding.kind == BindingKind::kCompilerTemporary && binding.scope == tree_.body_scope &&
            binding.declaration == DeclarationKind::kLet && binding.temporary == TemporaryReason::kPostfixValue &&
            declared_[site.binding.value] && !assigned_[site.binding.value], Error::kSnapshot);
        assigned_[site.binding.value] = 1;
        permitted[site.save.value] = permitted[site.read.value] = 1;
      }
      PrivateBindingUses(TemporaryReason::kPostfixValue, permitted);
    }
    const auto numeric_symbol = [&](SymbolId symbol) {
      return updates[symbol.value].has_value() ||
          tree_.symbols[symbol.value].temporary == TemporaryReason::kNumericUpdate;
    };
    for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
      const auto id = ExprId{static_cast<std::uint32_t>(i)};
      const auto& expression = tree_.expressions[i].expression;
      if (const auto* read = std::get_if<SymbolExpr>(&expression))
        Require(!numeric_symbol(read->symbol) || publications[read->symbol.value] ||
            (!postfix.empty() && postfix[read->symbol.value]), Error::kSnapshot);
      if (const auto* save = std::get_if<AssignmentExpr>(&expression))
        if (const auto* target = std::get_if<SymbolTarget>(&save->target); target && numeric_symbol(target->symbol)) {
          if (saves[target->symbol.value] != id) {
            // The ordinary result proof already checks any exception-save
            // enclosure and records the raw result published by this write.
            const auto* publication = flow_.definitions.Find(id);
            Require(publication && std::holds_alternative<OriginalResultDefinition>(publication->origin) &&
                publication->binding == target->symbol && publications[target->symbol.value] == publication->input &&
                !published[target->symbol.value], Error::kSnapshot);
            published[target->symbol.value] = 1;
          }
        }
      if (const auto* update = std::get_if<UpdateExpr>(&expression))
        Require((numeric_symbol(update->symbol) && updates[update->symbol.value] == id) ||
            (!natives.empty() && natives[i] == update->symbol), Error::kSnapshot);
    }
    for (std::size_t i = 0; i < publications.size(); ++i) {
      Require(!publications[i] || published[i], Error::kSnapshot);
    }
    for (const auto symbol : tree_.closure_captures) {
      Require(!numeric_symbol(symbol), Error::kSnapshot);
    }
  }
  // A save merged with the test that reads it carries both original sites.
  bool OriginIncludes(TreeOriginId origin, std::uint32_t site) {
    if (origin.value == site) return true;
    const auto* combined = std::get_if<CombinedOrigin>(&tree_.origins[origin.value]);
    if (!combined) return false;
    for (std::uint32_t i = 0; i < combined->part_count; ++i) {
      if (OriginIncludes(tree_.origin_parts[combined->first_part + i], site)) return true;
    }
    return false;
  }
  // `($v = a || b)?.c`: the phi's only definition is the assignment of its
  // owned selection, at the occurrence planning named.
  void SavedSelections() {
    if (evaluation_.saved_selections.empty()) return;
    PhaseArena local_rows;
    std::pmr::vector<std::optional<ExprId>> saves{&local_rows};
    saves.resize(tree_.expressions.size());
    for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
      const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[i].expression);
      if (assignment && std::holds_alternative<SymbolTarget>(assignment->target))
        saves[assignment->value.value] = ExprId{static_cast<std::uint32_t>(i)};
    }
    for (const auto value : evaluation_.saved_selections) {
      Require(evaluation_.logical_values[value.value].has_value(), Error::kSnapshot);
      const auto branch = *evaluation_.logical_values[value.value];
      Require(flow_.expressions[branch.value] && saves[flow_.expressions[branch.value]->value], Error::kSnapshot);
      const auto& save = std::get<AssignmentExpr>(tree_.expressions[saves[flow_.expressions[branch.value]->value]->value].expression);
      edges_->Bind(flow_.phis[value.value], std::get<SymbolTarget>(save.target).symbol, TemporaryReason::kPhiJoin);
    }
  }
  void PredicateSnapshots() {
    bool any = false;
    for (const auto& op : evaluation_.operations) { any |= op.kind == EvaluationKind::kPredicateSnapshot; }
    if (!any) return;
    PhaseArena local_rows;
    std::pmr::vector<std::optional<analysis::OpId>> sources{&local_rows};
    sources.resize(tree_.expressions.size());
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (evaluation_.operations[i].kind != EvaluationKind::kPredicateSnapshot) continue;
      Require(flow_.expressions[i].has_value(), Error::kSnapshot);
      auto& source = sources[flow_.expressions[i]->value]; Require(!source, Error::kSnapshot);
      source = analysis::OpId{static_cast<std::uint32_t>(i)};
      if (NativeBinding(*flow_.expressions[i]) ||
          ReceiverRoot(*source, *flow_.expressions[i]) != ReceiverValue::kNone)
        RootExpression(*source, *flow_.expressions[i]);
    }
    for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
      const auto& expression = tree_.expressions[i];
      const auto* assignment = std::get_if<AssignmentExpr>(&expression.expression);
      if (!assignment || StageValue(ExprId{static_cast<std::uint32_t>(i)}) != ExprId{static_cast<std::uint32_t>(i)} ||
          !sources[StageValue(assignment->value).value]) continue;
      const auto source = *sources[StageValue(assignment->value).value];
      // A receiver snapshot reuses the native receiver and has no save; an
      // assignment of that receiver (e.g. `super(...)` stored into a captured
      // cell) is an ordinary store, checked by its own flow.
      if (ReceiverRoot(source, assignment->value) != ReceiverValue::kNone) continue;
      Require(OriginIncludes(TreeOriginId{expression.origin.value}, graph_.ops[source.value].origin.value), Error::kSnapshot);
      RootExpression(source, ExprId{static_cast<std::uint32_t>(i)});
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      if (evaluation_.operations[i].kind == EvaluationKind::kPredicateSnapshot)
        Require(flow_.snapshots[i].has_value() || flow_.receivers[i] != ReceiverValue::kNone, Error::kSnapshot);
    }
  }
  ReceiverValue ReceiverRoot(analysis::OpId id, ExprId expression) const {
    const auto shape = DescribeEvaluation(graph_.ops[id.value].operation);
    if (!shape || shape->receiver == ReceiverValue::kNone) return ReceiverValue::kNone;
    const auto& node = tree_.expressions[expression.value].expression;
    switch (shape->receiver) {
      case ReceiverValue::kCurrent:
        if (const auto* read = std::get_if<ThisExpr>(&node); read && read->owner == tree_.owner)
          return ReceiverValue::kCurrent;
        break;
      case ReceiverValue::kInitialized:
        if (tree_.callable == CallableKind::kDerivedConstructor && std::holds_alternative<SuperCallExpr>(node))
          return ReceiverValue::kInitialized;
        break;
      case ReceiverValue::kNone: break;
    }
    return ReceiverValue::kNone;
  }
  std::optional<SymbolId> NativeBinding(ExprId expression) const {
    const auto* read = std::get_if<SymbolExpr>(&tree_.expressions[expression.value].expression);
    if (!read) return std::nullopt;
    const auto& symbol = tree_.symbols[read->symbol.value];
    if (symbol.kind != BindingKind::kParameter && symbol.kind != BindingKind::kFunctionSelf)
      return std::nullopt;
    Require(!written_[read->symbol.value], Error::kSnapshot);
    return read->symbol;
  }
  void ArgumentSnapshots() {
    const auto& prefixes = evaluation_.argument_prefixes;
    for (const auto root : prefixes.roots) {
      const auto use = *prefixes.owners[root.value];
      const auto roots = prefixes.For(use);
      if (roots.front() != root) continue;
      if (std::ranges::none_of(roots, [&](analysis::OpId prefix) {
        return evaluation_.operations[prefix.value].temporary.has_value();
      })) continue;
      const auto owner = std::get<analysis::OpId>(graph_.uses[use.value].owner);
      Require(flow_.expressions[owner.value].has_value(), Error::kPlacement);
      const auto& invocation = tree_.expressions[flow_.expressions[owner.value]->value].expression;
      const auto* call = std::get_if<CallExpr>(&invocation);
      const auto* hosted = std::get_if<ExplicitReceiverCallExpr>(&invocation);
      Require(call || hosted, Error::kPlacement);
      const auto arguments = call ? call->arguments : hosted->arguments;
      const auto& operation = graph_.ops[owner.value];
      const auto ordinal = use.value - operation.first_use.value;
      Require(arguments.first <= tree_.arguments.size() &&
          arguments.count <= tree_.arguments.size() - arguments.first &&
          arguments.count <= operation.use_count && ordinal < operation.use_count &&
          ordinal >= operation.use_count - arguments.count, Error::kPlacement);
      auto at = tree_.arguments[arguments.first + ordinal - (operation.use_count - arguments.count)];
      for (const auto prefix : roots) {
        const auto& node = tree_.expressions[at.value];
        const auto* sequence = std::get_if<SequenceExpr>(&node.expression);
        Require(sequence && node.origin.value == operation.origin.value, Error::kPlacement);
        RootExpression(prefix, sequence->left);
        at = sequence->right;
      }
    }
  }
  void RootExpression(analysis::OpId id, ExprId expression) {
    expression = StageValue(expression);
    Require(flow_.expressions[id.value].has_value(), Error::kPlacement);
    const auto value = *flow_.expressions[id.value];
    const auto& evaluation = evaluation_.operations[id.value];
    if (!evaluation.temporary) {
      Require(expression == value, Error::kPlacement);
      return;
    }
    if (expression == value) {
      if (const auto receiver = ReceiverRoot(id, expression); receiver != ReceiverValue::kNone) {
        Require(tree_.expressions[expression.value].origin.value == graph_.ops[id.value].origin.value,
            Error::kSnapshot);
        flow_.receivers[id.value] = receiver;
        return;
      }
      if (const auto binding = NativeBinding(expression)) {
        Require(tree_.expressions[expression.value].origin.value == graph_.ops[id.value].origin.value,
            Error::kSnapshot);
        flow_.snapshots[id.value] = *binding;
        return;
      }
    }
    const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[expression.value].expression);
    Require(assignment && StageValue(assignment->value) == value &&
        OriginIncludes(TreeOriginId{tree_.expressions[expression.value].origin.value}, graph_.ops[id.value].origin.value), Error::kSnapshot);
    const auto* target = std::get_if<SymbolTarget>(&assignment->target);
    Require(target != nullptr, Error::kSnapshot);
    const auto& symbol = tree_.symbols[target->symbol.value];
    Require(symbol.kind == BindingKind::kCompilerTemporary && symbol.scope == tree_.body_scope &&
            symbol.declaration == DeclarationKind::kLet && symbol.temporary == evaluation.temporary &&
            declared_[target->symbol.value] && !assigned_[target->symbol.value], Error::kSnapshot);
    assigned_[target->symbol.value] = 1;
    flow_.snapshots[id.value] = target->symbol;
    if(graph_.ops[id.value].result)
      flow_.definitions.Store(expression, {
          OriginalResultDefinition{id,*graph_.ops[id.value].result,assignment->value},target->symbol,value});
  }
  void Arm(std::optional<ControlId> first, StmtId block, TreeOriginId origin,
      analysis::EdgeId edge, std::size_t& pending, bool copies = true) {
    Require(tree_.statements[block.value].origin == origin, Error::kPlacement);
    const auto& syntax = sequences_.Block(block);
    std::uint32_t child = 0;
    if (copies) edges_->Consume(edge, syntax, child);
    if (!first) { Require(child == syntax.child_count, Error::kSequence); return; }
    Require(pending < tasks_.size(), Error::kResourceLimit);
    tasks_[pending++] = {*first, block, child};
  }

  const analysis::ValueProgram& graph_;
  const ControlPlan& control_;
  const EvaluationPlan& evaluation_;
  const FunctionTree& tree_;
  const ExceptionTreeInput* exceptions_;
  std::optional<ForOfEmissionView> iteration_;
  std::pmr::vector<std::optional<StmtId>> iteration_statements_{&verification_};
  std::pmr::vector<std::optional<ScopeId>> iteration_scopes_{&verification_};
  std::optional<ForInEmissionView> enumeration_;
  std::pmr::vector<std::optional<StmtId>> enumeration_statements_{&verification_};
  std::pmr::vector<std::optional<ScopeId>> enumeration_scopes_{&verification_};
  std::pmr::vector<std::optional<ScopeId>> native_activations_{&verification_};
  // Per deferred cell: original allocation block. Narrowing additionally
  // checks the independently derived private scope on either route.
  std::pmr::vector<std::optional<StmtId>> deferred_blocks_{&verification_};
  std::optional<CellLifetimes> deferred_scopes_;
  std::pmr::vector<std::optional<StmtId>> deferred_scope_blocks_{&verification_};
  std::optional<CarriedLifetimes> carried_;
  std::pmr::vector<std::optional<SymbolId>> carry_pending_{&verification_};
  std::pmr::vector<std::uint8_t> carry_pending_uses_{&verification_};
  std::size_t next_carry_declaration_ = 0;
  std::size_t next_carry_seed_ = 0;
  const CarriedExpressionCells* incoming_carriers_;
  const CompletionTreeView& sequences_;
  std::span<const ScopeId> expression_scopes_;
  TreeFlow flow_;
  struct SelectionTask { std::size_t region = 0; ExprId expression; std::optional<SymbolId> target; };
  std::pmr::vector<SelectionTask> selection_tasks_{&verification_};
  std::vector<SelectionRegion> owned_logicals_;
  std::span<const SelectionRegion> logicals_;
  std::pmr::vector<std::optional<std::size_t>> logical_branches_{&verification_};
  std::pmr::vector<std::uint8_t> original_prefixes_{&verification_};
  static constexpr std::uint8_t kPendingGuard = 2;
  std::size_t pending_guards_ = 0;
  std::pmr::vector<std::uint8_t> decision_branches_{&verification_};
  std::pmr::vector<std::optional<std::size_t>> placements_{&verification_};
  std::pmr::vector<std::uint8_t> assigned_{&verification_}, declared_{&verification_};
  std::pmr::vector<std::uint8_t> written_{&verification_};
  std::pmr::vector<TreeRegion> tasks_{&verification_};
  std::pmr::vector<std::optional<StmtId>> loops_{&verification_}, regions_{&verification_};
  std::pmr::vector<std::optional<std::uint32_t>> forward_prefixes_{&verification_};
  std::optional<TreeEdgeFlow> edges_;
};

std::variant<TreeFlow, TreeFlowError> VerifyFlow(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    const ExceptionTreeInput* exceptions,
    TreeControlCheck control_check, TreeLocation* failure_location, TreeCensusFailure* census,
    const CarriedExpressionCells* incoming, TreeAssemblyFacts* assembly) {
  if (failure_location) *failure_location = {};
  try {
    // Partial syntax is printable, but cannot certify correspondence to a whole
    // function. Keep the old semantic route from interpreting a gap as a no-op.
    Require(tree.recovery_issues.empty(), Error::kStructure);
    Require(tree.value_revision == graph.revision && tree.cfg_revision == graph.cfg_revision, Error::kRevision);
    if (assembly && !assembly->Matches(graph, control, evaluation, exceptions)) return Error::kRevision;
    auto* iteration = assembly ? assembly->TakeIteration() : nullptr;
    auto* enumeration = assembly ? assembly->TakeEnumeration() : nullptr;
    PhaseArena scope_storage;
    const auto structure = VerifyTreeScopes(tree, scope_storage, nullptr, census);
    if (const auto* error = std::get_if<TreeStructureError>(&structure)) {
      if (*error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
      if (*error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
      if (census && census->kind == TreeCensusError::kOrphanExpression &&
          census->origin.value < tree.origins.size()) {
        // A census can fail before origin-table validation. Follow the
        // expression's preserved first anchor with bounds and order checks.
        // Keep the full origin in the failure. Continuation recovery still
        // has to prove the raw CFG scope.
        auto anchor = census->origin;
        while (const auto* combined = std::get_if<CombinedOrigin>(&tree.origins[anchor.value])) {
          if (combined->part_count < 2 || combined->first_part >= tree.origin_parts.size() ||
              combined->part_count > tree.origin_parts.size() - combined->first_part)
            return Error::kStructure;
          const auto first = tree.origin_parts[combined->first_part];
          if (first.value >= anchor.value) return Error::kStructure;
          anchor = first;
        }
        const auto& origin = tree.origins[anchor.value];
        const auto* site = std::get_if<OriginalSite>(&origin);
        if (site) {
          for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
            const auto& op = graph.ops[i]; const auto& origin = graph.origins[op.origin.value];
            if (origin.site != site->site || origin.pc != site->pc) continue;
            if (census->operation) { census->operation.reset(); break; }
            census->operation = analysis::OpId{i};
          }
          if (failure_location) {
            if (census->operation) *failure_location = OperationLocation(graph, *census->operation, tree.method);
            failure_location->expression = census->expression;
          }
        } else if (failure_location) {
          const auto* port = std::get_if<EdgeOrigin>(&origin);
          if (port && port->edge.value < graph.edges.size()) {
            const auto from = graph.edges[port->edge.value].source;
            if (from.value < graph.phases.size()) {
              if (const auto op = graph.phases[from.value].operation)
                *failure_location = OperationLocation(graph, *op, tree.method);
            }
            failure_location->edge = port->edge;
            failure_location->block = from;
            failure_location->expression = census->expression;
          }
        }
      }
      return Error::kStructure;
    }
    const auto& syntax = std::get<TreeScopeRows>(structure);
    // Verification borrows the syntax tree. No traversal to price its storage.
    std::optional<ScopedExceptionControlCheck> checked_control;
    if (exceptions && control_check == TreeControlCheck::kFresh) {
      checked_control.emplace(exceptions->body, graph, exceptions->input, exceptions->regions,
          exceptions->control, exceptions->for_of ? &exceptions->for_of->ownership : nullptr);
      const auto regions = VerifyExceptionControl(exceptions->body, graph, exceptions->input,
          exceptions->regions, exceptions->control, exceptions->for_of?&exceptions->for_of->ownership:nullptr);
      if (const auto* error = std::get_if<ExceptionControlError>(&regions)) {
        if (*error == ExceptionControlError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ExceptionControlError::kWorkLimit) return Error::kWorkLimit;
        return Error::kControl;
      }
    } else if (!exceptions && control_check == TreeControlCheck::kFresh) {
      const auto regions = VerifyControlPlan(graph, control);
      if (const auto* error = std::get_if<ControlError>(&regions)) {
        if (*error == ControlError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ControlError::kWorkLimit) return Error::kWorkLimit;
        return Error::kControl;
      }
    }
    // A tree can consume an incoming expression inside its original scope
    // even when the physical copy edge is outside. ExpressionScopes checks
    // the actual producer site once source constructs own the incoming value.
    const ScopedExceptionLayout catch_layout(graph, exceptions ? &exceptions->regions.layout : nullptr);
    const auto effects = exceptions ? VerifyPhasedEvaluationPlan(graph, evaluation, exceptions->for_of ? &*exceptions->for_of : nullptr) :
        VerifyEvaluationPlan(graph, evaluation);
    if (const auto* error = std::get_if<EvaluationFailure>(&effects)) {
      if (*error == EvaluationError::kResourceLimit) return Error::kResourceLimit;
      if (*error == EvaluationError::kWorkLimit) return Error::kWorkLimit;
      return Error::kEvaluation;
    }
    CompletionPlan owned_completions;
    const auto* completions = assembly ? assembly->Completions() : nullptr;
    const auto plan = [&]() -> const CompletionPlan& {
      if (completions) return *completions;
      Require(exceptions != nullptr, Error::kControl);
      auto result = BuildCompletionPlan(graph, exceptions->regions, exceptions->control, evaluation);
      if (const auto* error = std::get_if<CompletionError>(&result)) {
        if (*error == CompletionError::kWorkLimit) throw Error::kWorkLimit;
        if (*error == CompletionError::kResourceLimit) throw Error::kResourceLimit;
        throw Error::kControl;
      }
      owned_completions = std::get<CompletionPlan>(std::move(result));
      completions = &owned_completions;
      return *completions;
    };
    const bool projected = !tree.finalizers.empty() || !tree.yield_returns.empty();
    // The internal handoff borrows completed path facts. Inverse tree and
    // independent VM port verification still check the actual source syntax.
    const CompletionTreeView sequences(tree, projected ? plan() : owned_completions);
    auto result = [&] {
      FlowCheck check(graph, control, evaluation, tree, sequences,
                      syntax.expression_scopes, exceptions, incoming, assembly);
      return check.Run(iteration, enumeration);
    }();
    // Unedited synchronous returns can still own a notification after close.
    // Wait for the verified close boundaries before requesting a standalone plan.
    if (!projected && evaluation.concurrent && result.for_of && !result.for_of->retained_close_sites.empty())
      BindNotifiedReturns(graph, evaluation, plan(), result, tree);
    result.requires_ark_generator = syntax.requires_ark_generator;
    // The structural verifier's scope map was borrowed only during FlowCheck.
    return result;
  } catch (const FlowFailure& failure) {
    if (failure_location) *failure_location = failure.location;
    return failure.kind;
  } catch (Error error) { return error;
  } catch (EvaluationError error) {
    if (error == EvaluationError::kWorkLimit) return Error::kWorkLimit;
    if (error == EvaluationError::kResourceLimit) return Error::kResourceLimit;
    return Error::kEvaluation;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<TreeFlow, TreeFlowError> VerifyTreeFlow(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const FunctionTree& tree, TreeLocation* failure_location, TreeCensusFailure* census,
    const CarriedExpressionCells* incoming, TreeControlCheck control_check, TreeAssemblyFacts* assembly) {
  return VerifyFlow(graph, control, evaluation, tree, nullptr, control_check, failure_location, census, incoming, assembly);
}
std::variant<TreeFlow, TreeFlowError> VerifyExceptionTreeFlow(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, const FunctionTree& tree, TreeControlCheck control_check, TreeLocation* failure_location, TreeCensusFailure* census,
    const CarriedExpressionCells* incoming, TreeAssemblyFacts* assembly) {
  const auto staged = WithResultStages(exceptions, evaluation);
  return VerifyFlow(graph, staged.control.skeleton, evaluation, tree, &staged, control_check, failure_location, census, incoming, assembly);
}
}  // namespace abcd::source
