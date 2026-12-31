// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "../worker_context.h"
#include "binding_normalization.h"
#include "binding_storage.h"
#include "recovery_changes.h"
#include "source_names.h"
#include "source_name_retirement.h"
#include "binding_initializer.h"
#include "projection_analyses.h"
#include "close_frame_selection.h"
#include "generator_invocation_syntax.h"
#include "declaration_retirement.h"
#include "snapshot_projection.h"
#include "original_flow.h"
#include "super_store.h"
#include "lexical_super.h"
#include "expression_observation.h"
#include "recovery_schedule.h"
#include "recovery_worklist.h"
#include "recovery_progress.h"
#include "recovery_projection.h"
#include "method_recovery.h"
#include "binding_interference.h"
#include "storage_coalescing.h"
#include "definition_elision.h"
#include "flow_dominance.h"
#include "flow_definitions.h"
#include "flow_constants.h"
#include "flow_kind_scratch.h"
#include "flow_copies.h"
#include "flow_statements.h"
#include "primitive_value.h"
#include "flow_motion.h"
#include "class_tree.h"
#include "expression_children.h"
#include "loop_syntax.h"
#include "loop_declarations.h"
#include "loop_entry_projection.h"
#include "nullish_syntax.h"
#include "statement_children.h"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd {
source::FlowKindStorage& WorkerContext::RecoveryRows() {
  if (!recovery_) {
    // Keep the common arena path constant-initialized. Only a thread
    // actually planning bindings needs the block pool and its destructor.
    static thread_local source::FlowKindStorage rows;
    recovery_ = &rows;
  }
  return *recovery_;
}
}
namespace abcd::source {
namespace {
struct BindingUses {
  std::optional<StmtId> declaration, legacy_initializer;
  std::optional<ExprId> first;
  std::optional<std::size_t> first_container, last_container;
  bool escaped = false, outside_body = false;
  bool private_storage = false, module_alias = false, named_creation = false;
  bool required_snapshot = false;
  bool generation_storage = false;
  bool field_receiver_write = false;
  [[nodiscard]] bool RetainsStorage() const { return required_snapshot || generation_storage; }
};
using DeclarationSite=RecoveryDeclarationSite;
struct DeclarationEdit { DeclarationSite site; BindingInitializer initializer; StmtId previous; };
struct ContainerRange { std::size_t begin = 0, end = 0; };
struct ProjectionObservation { SymbolId symbol; StmtId owner; };
struct ExpressionVisit {
  ExprId expression;
  bool finish = false;
  bool field_receiver = false;
};
struct StatementVisit {
  StmtId statement;
  std::optional<StmtId> container;
  std::optional<StmtId> lexical;
  std::optional<StmtId> projector;
  std::size_t child = 0;
  bool projected = false;
  bool entered = false;
  ScopeId scope;
  std::optional<StmtId> entry;
};
class Initializers {
 public:
  Initializers(const FunctionTree& tree, const LoopSyntax& loops, const NullishSyntax& nullish,
      const OriginalFlow* original, const GeneratorInvocationSyntax* invocation)
      : tree_(tree), loops_(loops), nullish_(nullish), original_(original), invocation_(invocation) {
    if(original_)CheckOriginalFlow(tree_,*original_);
    cells_=AnalyzeSourceCells(tree_);
    // These columns have one fixed shape and leave the planner together.
    // Keep movable solver output and variable-length rows independently owned.
    PackColumns(
        ColumnSize{plan_.statements, tree.statements.size()},
        ColumnSize{plan_.omitted, tree.statements.size()},
        ColumnSize{plan_.statement_values, tree.statements.size()},
        ColumnSize{plan_.loop_declarations, tree.statements.size()},
        ColumnSize{plan_.forwarded_values, tree.statements.size()},
        ColumnSize{plan_.literals, tree.symbols.size()},
        ColumnSize{plan_.read_literals, tree.expressions.size()},
        ColumnSize{plan_.read_bindings, tree.symbols.size()},
        ColumnSize{plan_.read_sources, tree.expressions.size()},
        ColumnSize{plan_.aliases, tree.symbols.size()},
        ColumnSize{plan_.storage, tree.symbols.size()},
        ColumnSize{plan_.undefined_stores, tree.statements.size()},
        ColumnSize{plan_.declaration_values, tree.statements.size()},
        ColumnSize{plan_.declaration_completions, tree.statements.size()},
        ColumnSize{plan_.replacements, tree.expressions.size()},
        ColumnSize{plan_.transports, tree.expressions.size()},
        ColumnSize{plan_.entry_counts, loops.initializer_roots.size() + 1},
        ColumnSize{plan_.child_counts, tree.children.size() + 1});
    completions_.resize(tree.expressions.size());
    container_parents_.resize(tree.statements.size());
    container_order_.resize(tree.statements.size());
    statement_order_.resize(tree.statements.size());
    uses_.resize(tree.symbols.size()); projected_.resize(tree.statements.size());
    original_declarations_.resize(tree.symbols.size());
    declaration_sites_.resize(tree.symbols.size());
    declaration_containers_.resize(tree.statements.size());
    containers_.resize(tree.statements.size());
    lexical_.resize(tree.statements.size()); projectors_.resize(tree.statements.size());
    retained_bodies_.resize(tree.statements.size());
    projection_observations_.resize(ProjectionCapacity());
    expressions_.resize(tree.expressions.size()); statements_.resize(tree.statements.size());
    statement_owners_.resize(tree.statements.size());
    source_scope_regions_.resize(tree.scopes.size());
    source_allocations_.resize(tree.statements.size());
    loop_entry_occurrences_.resize(tree.statements.size());
    canonical_scopes_.resize(tree.statements.size());
    expression_owners_.resize(tree.expressions.size());expression_projections_.resize(tree.expressions.size());
    // A projected result now covers all arms. Moving just the taken arm's
    // original RHS to a copy or return would detach the call from its guard.
    for (std::size_t i = 0; i < nullish_.statement_assignments.size(); ++i) {
      const auto assignment = nullish_.statement_assignments[i];
      if (!assignment || (nullish_.statement_forms[i] != NullishStatementForm::kConditionalStore &&
          !nullish_.statement_transfers[i] &&
          (nullish_.statement_tail_effects.empty() || !nullish_.statement_tail_effects[i]) &&
          (nullish_.guarded_call_completions.empty() || !nullish_.guarded_call_completions[i]))) continue;
      const auto& store = std::get<AssignmentExpr>(tree.expressions[assignment->value].expression);
      uses_[std::get<SymbolTarget>(store.target).symbol.value].required_snapshot = true;
    }
    // Shared exception stages are physical prefix writes. Eliminating their
    // storage would require the deferred catch-entry/bypass certificate; do
    // not let ordinary copy/slot cleanup silently invent that projection.
    const auto require_snapshot = [&](ExprId assignment) {
      const auto* definition = original_->definitions.Find(assignment);
      RequireTree(definition != nullptr, TreeStructureError::kOwnership);
      uses_[definition->binding.value].required_snapshot = true;
    };
    if (original_) {
      // The generation proof owns both the installed cell and its private
      // pending slot. Ordinary declaration, copy, and storage proofs work
      // on values; they cannot move or share either slot's lexical unit.
      for (const auto& slot : original_->carried_slots) {
        RequireTree(original_->cells && slot.cell.value < original_->cells->bindings.size() &&
            slot.pending.value < uses_.size(), TreeStructureError::kOwnership);
        const auto binding = original_->cells->bindings[slot.cell.value].binding;
        RequireTree(binding.value < uses_.size(), TreeStructureError::kOwnership);
        uses_[binding.value].generation_storage = true;
        uses_[slot.pending.value].generation_storage = true;
      }
      for (const auto& stage : original_->exception_stages) require_snapshot(stage.assignment);
      for (const auto& stage : original_->close_exception_stages) require_snapshot(stage.assignment);
      for (const auto& stage : original_->forwarded_exception_stages) require_snapshot(stage.assignment);
      for (const auto assignment : original_->enumeration_steps.assignments) require_snapshot(assignment);
      if (original_->iterations) {
        for (const auto assignment : original_->iterations->step_assignments) require_snapshot(assignment);
        if (!original_->iterations->retained_returns.empty()) {
          // Closing a native iterator can enter a real catch before the selected
          // cleanup runs. Its private selector and resets are one lexical unit.
          for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
            if (tree_.symbols[i].temporary == TemporaryReason::kPendingCompletion)
              uses_[i].generation_storage = true;
          }
        }
      }
    }
    if (tree_.home_object != HomeObjectBinding::kNone) {
      // Super printing substitutes native receiver syntax at this occurrence.
      // Keep the base's saved receiver so forwarding cannot move effects into
      // an operand that has no independent source evaluation.
      for (const auto& node : tree_.expressions) {
        const auto base = SuperPropertyBase(node.expression);
        if (!base || SuperReceiverForm(tree_, *base) != SuperReceiver::kLocal) continue;
        const auto& symbol = std::get<SymbolExpr>(tree_.expressions[base->value].expression);
        uses_[symbol.symbol.value].required_snapshot = true;
      }
    }
  }
  BindingInitializers Run() {
    // Syntax-only native iteration has no original-flow correspondence yet.
    // Direct printing retains every declaration/expression verbatim; never
    // run recovery transformations over a fabricated enumeration protocol.
    const bool syntax_only=loops_.syntax_only_iteration && (!original_ || !original_->iterations);
    if (syntax_only) RequireTree(!original_, TreeStructureError::kUnsupportedSyntax);
    if (!tree_.recovery_issues.empty() || syntax_only) {
      // Unknown control prevents semantic simplification, but printer clients
      // still require occurrence-indexed summaries. Publish conservative facts
      // on this terminal path too; an absent array is not an unknown effect.
      plan_.evaluations.resize(tree_.expressions.size());
      plan_.normal_stores.resize(tree_.expressions.size());
      return Finish();
    }
    IndexLiteralTexts();
    IndexValueEquations();
    for(std::size_t i=0;i<uses_.size();++i){uses_[i].escaped=cells_.access[i]!=CellVisibility::kClosed;}
    for (const auto& alias : tree_.modules) {
      uses_[alias.symbol.value].module_alias = true;
    }
    for (const auto& parameter : tree_.parameters) {
      if (parameter.initializer) Scan(*parameter.initializer, {}, {});
    }
    // Expression programs cannot host statement declarations. Loop entry may
    // instead use ForDeclaration after the common completion/scope proof.
    // A loop expression owns a nested nullish statement's destination scope;
    // retain that outer owner regardless of statement arena numbering.
    for (std::size_t i = 0; i < tree_.statements.size(); ++i) {
      if (loops_.initializer_owners[i]) { projected_[i] = 1; projectors_[i] = loops_.initializer_owners[i]; }
      if (!nullish_.statement_omitted_by.empty() && nullish_.statement_omitted_by[i]) {
        projected_[i] = 1; if (!projectors_[i]) projectors_[i] = nullish_.statement_omitted_by[i];
      }
      if (!nullish_.statement_projections.empty() && nullish_.statement_projections[i]) {
        projected_[i] = 1; if (!projectors_[i]) projectors_[i] = StmtId{static_cast<std::uint32_t>(i)};
      }
      if (std::holds_alternative<LoopStmt>(tree_.statements[i].statement)) {
        if (const auto& condition = loops_.conditions[i]) {
          if (condition->body) retained_bodies_[condition->body->value] = StmtId{static_cast<std::uint32_t>(i)};
          const auto& block = std::get<BlockStmt>(tree_.statements[condition->header.value].statement);
          for (unsigned child = 0; child < condition->header_count; ++child) {
            const auto root = tree_.children[block.first_child + child];
            projected_[root.value] = 1; projectors_[root.value] = StmtId{static_cast<std::uint32_t>(i)};
          }
        }
        if (const auto& transition = loops_.transitions[i]) {
          const auto& block = std::get<BlockStmt>(tree_.statements[transition->block.value].statement);
          for (auto child = transition->first; child < transition->end; ++child) {
            const auto root = tree_.children[block.first_child + child];
            projected_[root.value] = 1; projectors_[root.value] = StmtId{static_cast<std::uint32_t>(i)};
          }
        }
      }
      if (const auto first = loops_.tail_starts[i]) {
        const auto& block = std::get<BlockStmt>(tree_.statements[i].statement);
        for (auto child = *first; child < block.child_count; ++child) {
          projected_[tree_.children[block.first_child + child].value] = 1;
        }
      }
    }
    std::uint32_t ordinal = 0;
    std::size_t pending = 1; statements_[0] = {tree_.body};statements_[0].scope=tree_.body_scope;
    while (pending) {
      auto& visit = statements_[pending - 1];
      const auto& node = tree_.statements[visit.statement.value].statement;
      if (!visit.entered) {
        if(const auto* block=std::get_if<BlockStmt>(&node))visit.scope=block->scope;
        if(loops_.initializer_owners[visit.statement.value])visit.entry=visit.statement;
        loop_entry_occurrences_[visit.statement.value].root=visit.entry;
        canonical_scopes_[visit.statement.value]=visit.scope;
        // LoopBody prints this owned continuing occurrence as a native
        // statement, outside its condition expression. Restore that lifetime
        // before applying its own nested projections; no arm/layout matching.
        if (retained_bodies_[visit.statement.value] == visit.projector && visit.projector) {
          visit.projector.reset(); visit.projected = false;
        }
        statement_order_[visit.statement.value] = ordinal++;
        visit.entered = true; visit.projected |= projected_[visit.statement.value] != 0;
        if (!visit.projector) visit.projector = projectors_[visit.statement.value];
        // A prospective ForDeclaration owns test/body/update as one lexical
        // lifetime. Entry observations resolve to this owner after traversal;
        // outside/catch/finally reads remain outside its subtree interval.
        if (std::holds_alternative<BlockStmt>(node) || loops_.initializers[visit.statement.value]) {
          container_parents_[visit.statement.value] = visit.lexical;
          container_order_[next_container_] = visit.statement;
          containers_[visit.statement.value].begin = next_container_++;
          visit.lexical = visit.statement;
          // Index canonical scope at the same lexical census boundary as projected
          // regions. Later passes consume this fact without rescanning syntax.
          if(const auto* block=std::get_if<BlockStmt>(&node)) {
            source_scope_regions_[block->scope.value]=SourceRegionId{visit.statement.value};
            source_allocations_[visit.statement.value]=block->scope;
          } else source_allocations_[visit.statement.value]=LegacyLoopAllocation{};
        }
        lexical_[visit.statement.value] = visit.lexical;
        statement_owners_[visit.statement.value]=visit.projector?visit.projector:visit.lexical;
        Enter(visit);
      }
      const auto child = StatementChild(node, visit.child++, [&](const BlockStmt& block) {
        return std::span<const StmtId>(tree_.children).subspan(block.first_child, block.child_count);
      });
      if (!child) {
        if (std::holds_alternative<BlockStmt>(node) || loops_.initializers[visit.statement.value])
          containers_[visit.statement.value].end = next_container_;
        --pending; continue;
      }
      const auto container = std::holds_alternative<BlockStmt>(node) ? std::optional{visit.statement} : std::nullopt;
      const auto projected = visit.projected; const auto lexical = visit.lexical; const auto projector = visit.projector;
      const auto scope=visit.scope;
      statements_[pending++] = {*child, container, lexical, projector, 0, projected};
      statements_[pending-1].scope=scope;
      statements_[pending-1].entry=visit.entry;
    }
    for(auto& owner:statement_owners_) {if(owner)owner=lexical_[owner->value];}
    // Syntax recovery owns source region construction once. Publish current
    // occurrence ownership to the shared flow; consumers never infer lifetime
    // from a declaration's old arena position or perform another scope census.
    auto source_layout = std::make_shared<SourceScopeLayout>();
    source_layout->regions.resize(tree_.statements.size());
    source_layout->occurrences.resize(tree_.statements.size());
    for(std::size_t i=0;i<tree_.statements.size();++i) {
      source_layout->regions[i]={{containers_[i].begin},{containers_[i].end}};
      if(statement_owners_[i])source_layout->occurrences[i]=SourcePosition{containers_[statement_owners_[i]->value].begin};
      if(loop_entry_occurrences_[i].root)if(const auto region=source_scope_regions_[canonical_scopes_[i].value])
        loop_entry_occurrences_[i].enclosing=SourcePosition{containers_[region->value].begin};
    }
    for(std::size_t i=0;i<uses_.size();++i){original_declarations_[i]=uses_[i].declaration;}
    for(std::size_t i=0;i<expression_owners_.size();++i) {
      if(expression_projections_[i]&&expression_owners_[i])expression_owners_[i]=lexical_[expression_owners_[i]->value];
    }
    // Native expression programs execute in their existing projection owner's
    // scope (for headers/updates or optional expressions), not the canonical
    // body block. Resolve after traversal: initializer owners can follow roots.
    // Outermost projection ownership propagates through all descendants.
    for (std::size_t i = 0; i < projection_count_; ++i) {
      const auto& observation = projection_observations_[i];
      ObserveContainer(uses_[observation.symbol.value], lexical_[observation.owner.value]);
    }
    // Shared spelling activation publishes nearest-shadow facts once. These
    // canonical names match final reference resolution; projected lifetimes
    // and initialization remain separate current-revision facts.
    auto spelling=AnalyzeTreeSpellings(tree_);
    unique_spellings_=std::move(spelling.unique);
    source_layout->spellings=std::move(spelling.bindings);
    source_layout->names=std::move(spelling.names);
    // TreeScopeCheck numbers spelling groups in name order. With a single
    // owner per group this also orders every future subset of retained names.
    if (std::ranges::all_of(unique_spellings_, [](auto unique) { return unique != 0; })) {
      auto& owners = source_layout->spelling_owners;
      owners.resize(source_layout->spellings.size());
      for (std::size_t i = 0; i < owners.size(); ++i) {
        const auto spelling_id = source_layout->spellings[i].value;
        RequireTree(spelling_id < owners.size(), TreeStructureError::kOwnership);
        owners[spelling_id] = SymbolId{static_cast<std::uint32_t>(i)};
      }
    } else {
      const auto& shadowed = spelling.shadowed;
      source_shadows_.reserve(shadowed.size());
      for (std::size_t i = 0; i < shadowed.size(); ++i) {
        if (shadowed[i]) source_shadows_.push_back({*shadowed[i], source_scope_regions_[tree_.symbols[i].scope.value],
                                                  SymbolId{static_cast<std::uint32_t>(i)}});
      }
    }
    source_layout_ = std::move(source_layout);
    // Source entry identity is adapted once after capture/signature census.
    // Mapped arguments and unmodeled signature observations cannot ground a
    // stable value. Retained body writes are checked by the common value solver.
    mapped_arguments_=cells_.mapped_arguments;
    stable_entries_.resize(uses_.size());
    for(std::size_t i=0;i<uses_.size();++i){const auto kind=tree_.symbols[i].kind;
      stable_entries_[i]=!uses_[i].escaped&&!uses_[i].outside_body&&
          ((kind==BindingKind::kParameter&&!mapped_arguments_)||kind==BindingKind::kFunctionSelf);}
    PrepareBindingScopes();
    kind_scratch_.Acquire(WorkerContext::Current().RecoveryRows());
    method_.emplace(tree_, original_, std::span<const ExprId>(completions_).first(completion_count_),
                    value_equations_, plan_.primitives, &kind_scratch_.arena);
    method_->candidate.traversal = std::move(kind_scratch_.traversal);
    if(original_&&!original_->object_rests.empty()) {
      VerifyObjectRestSurface(tree_,*original_);
      auto retained=BuildProjectedFlow(plan_,declaration_sites_);
      PublishScopeUses(retained.flow);
      PublishDerivedSuperPrefixes(retained.flow);
      plan_.repeated_pattern_saves=std::move(retained.flow.repeated_pattern_saves);
      plan_.normal_stores=std::move(retained.expressions.normal_stores);
      plan_.evaluations=std::move(retained.expressions.evaluations);
      kind_scratch_.Retire(retained);
      for(std::size_t i=0;i<loops_.initializer_roots.size();++i){plan_.entry_counts[i+1]=plan_.entry_counts[i]+!plan_.omitted[loops_.initializer_roots[i].statement.value];}
      return Finish();
    }
    progress_.emplace(tree_.expressions.size(), tree_.statements.size(), tree_.symbols.size(), &kind_scratch_.arena);
    do {
      RunStage();
      Reach(RecoveryBarrier::kStorage);
      RunStage();
      Reach(RecoveryBarrier::kReadValues);
      RunStage();
    } while(schedule_.ReopenSemanticInputs());
    Reach(RecoveryBarrier::kGrammar);
    if(!loops_.initializer_roots.empty())RunPass(Pass::kLoopInitializers);
    RunPass(Pass::kLoopDeclarations);
    RunPass(Pass::kDeclarationKinds);
    for (std::size_t i = 0; i < loops_.initializer_roots.size(); ++i) {
      plan_.entry_counts[i + 1] = plan_.entry_counts[i] +
          !plan_.omitted[loops_.initializer_roots[i].statement.value];
    }
    PublishScopeUses(CurrentFlow());
    AnalyzeExpressions();
    const auto& flow = CurrentFlow();
    CurrentFacts().analyses.reset();  // End all queries before moving projection fields.
    plan_.normal_stores = std::move(CurrentFacts().projection->expressions.normal_stores);
    plan_.evaluations = std::move(CurrentFacts().projection->expressions.evaluations);
    RetireFieldGuardStorage(flow);
    PublishDerivedSuperPrefixes(flow);
    plan_.frame_returns_verified = flow.frame_returns_verified;
    if (plan_.frame_returns_verified && tree_.close_frame_selection) {
      for (const auto& read : tree_.close_frame_selection->reads) {
        if (!std::holds_alternative<CloseFrameIntrinsic>(read.value)) continue;
        // A proof derived from the representative lexical value cannot
        // justify a rewrite that also runs on the intrinsic-valued path.
        const auto expression = read.expression.value;
        plan_.frame_returns_verified &= expression < flow.normal_kinds.size() &&
            expression < flow.normal_truths.size() && expression < plan_.replacements.size() &&
            flow.normal_kinds[expression] == analysis::ValueKinds::Language() &&
            flow.normal_truths[expression] == TruthDomains::All() && !plan_.replacements[expression];
      }
    }
    if (tree_.close_frame_selection && tree_.close_frame_selection->live) {
      const auto& selected = *tree_.close_frame_selection->live;
      const bool retained = std::ranges::all_of(selected.reads, [&](const auto& read) {
        const auto* alternate = std::get_if<LiveFrameCell>(&read.alternate);
        return !plan_.replacements[read.expression.value] && (!alternate ||
            (plan_.Storage(alternate->symbol) == alternate->symbol && !plan_.literals[alternate->symbol.value]));
      });
      if (retained) {
        auto placement = PlaceFrameMarkers(tree_, flow, selected, nullish_);
        if (placement) {
          plan_.frame_markers = std::move(placement->statements);
          plan_.frame_resets_before = std::move(placement->reset_before);
          plan_.frame_resets_return = std::move(placement->reset_return);
          plan_.frame_transfers_before = std::move(placement->transfer_before);
          plan_.frame_transfers_return = std::move(placement->transfer_return);
          plan_.frame_resets_after = std::move(placement->reset_after);
          plan_.frame_capture_handlers = std::move(placement->capture_handlers);
          plan_.frame_predicate_resets = std::move(placement->reset_predicates);
        }
      }
    }
    plan_.repeated_pattern_saves=std::move(CurrentFacts().projection->flow.repeated_pattern_saves);
    return Finish();
  }
 private:
  using Pass=RecoveryPass;
  enum class DeclarationPlacement {kStatement,kLoop};
  using ExpressionFacts=RecoveryExpressionFacts;
  struct BindingExtent {
    std::optional<std::size_t> first;
    std::size_t last = 0;
    std::size_t writes = 0;
    bool outside = false;
  };
  // All event-indexed and expression facts belong to one immutable projection.
  // A semantic commit destroys this aggregate, so adding an analysis cannot
  // accidentally omit its invalidation. Proved spelling-only edits may transfer
  // the owner's revision; an exact accepted trial may become the new owner.
  struct ProjectionFacts {
    explicit ProjectionFacts(ProjectionRevision r) : revision(r) {}
    ProjectionRevision revision;
    std::optional<RecoveryProjection> projection;
    std::optional<ProjectionAnalyses> analyses;
    // Only the immutable reference stream and lexical owner census enter
    // this index. An accepted trial starts with its own empty index.
    std::optional<std::vector<BindingExtent>> extents;
    // Placement and storage consume the same immutable projection. The
    // first consumer takes its order once. An unsuccessful storage trial
    // must not force declaration selection to rebuild the dominator tree.
    std::optional<FlowInitializationOrder> placement;
    const FlowDominance* ExistingDominance() {
      return placement ? &Placement().order : projection->PlacementDominance();
    }
    FlowInitializationOrder& Placement() {
      if (!placement) {
        auto result = projection->TakePlacementOrder();
        if (const auto* error = std::get_if<TreeStructureError>(&result)) throw *error;
        placement.emplace(std::get<FlowInitializationOrder>(std::move(result)));
      }
      RequireTree(placement->order.Matches(projection->flow), TreeStructureError::kOwnership);
      return *placement;
    }
  };
  ProjectionFacts& CurrentFacts() const {
    RequireAnalysis();
    if(!facts_)facts_.emplace(schedule_.Revision());
    schedule_.RequireCurrent(facts_->revision);
    return *facts_;
  }
  // The first write enters a one-way commit phase. Analysis cannot observe a
  // partly applied batch, and scheduling derives changes from the revision,
  // never a hand-maintained boolean returned by an individual pass.
  void RetainFacts(RecoveryFactSet required) const {
    RequireAnalysis();if(!facts_)return;
    schedule_.RequireCurrent(facts_->revision);
    if (facts_->analyses) facts_->analyses->Retain(required);
  }
  void RunStage() {
    worklist_.emplace(schedule_.CurrentStage());
    for(;;) {
      if(const auto pass=worklist_->Next())RunPass(*pass);
      else if(const auto prerequisite=schedule_.Prerequisite(RecoveryBarrier::kDemand))RunPassOnce(*prerequisite);
      else break;
    }
    worklist_.reset();
  }
  bool RunPass(Pass pass) {
    while(const auto prerequisite=schedule_.Prerequisite(pass))RunPassOnce(*prerequisite);
    return RunPassOnce(pass);
  }
  void Reach(RecoveryBarrier barrier) {
    while(const auto prerequisite=schedule_.Prerequisite(barrier))RunPassOnce(*prerequisite);
    schedule_.Arrive(barrier);
  }
  bool RunPassOnce(Pass pass) {
    ++cost_.attempts;
    const bool grammar=schedule_.CurrentStage()==RecoveryStage::kGrammar;
    changes_.Clear();schedule_.Start(pass);const auto before=schedule_.Revision();
    RequireTree(!retirement_ || pass == Pass::kBindings, TreeStructureError::kOwnership);
    if (schedule_.AlreadyStable()) {
      RequireTree(!retirement_, TreeStructureError::kOwnership);
      return schedule_.Finish();
    }
    // Demand and liveness share one immutable revision across pass boundaries.
    // A pass that finds no candidate should leave both available. Actual
    // declaration and snapshot trials release scratch consumers before
    // building a second projection. Semantic commits invalidate all facts.
    auto retained = RetainedFacts(pass);
    retained.Add(RecoveryFact::kDemand);
    retained.Add(RecoveryFact::kLiveness);
    RetainFacts(retained);
    switch(pass) {
      case Pass::kDeclarations:Declarations(DeclarationPlacement::kStatement);break;
      case Pass::kLoopInitializers:Declarations(DeclarationPlacement::kLoop);break;
      case Pass::kDeclarationKinds:DeclarationKinds();break;
      case Pass::kConstants:Constants();break;
      case Pass::kBindingValues:BindingValues();break;
      case Pass::kAliases:Aliases();break;
      case Pass::kSnapshots:ForwardSnapshots();break;
      case Pass::kLoopDeclarations:ProjectLoopDeclarations();break;
      case Pass::kStoredResults:ElideStoredResults();break;
      case Pass::kDeadDefinitions:ElideDeadDefinitions();break;
      case Pass::kBindings:ElideUnusedBindings();break;
      case Pass::kStatementValues:ProjectStatementValues();break;
      case Pass::kInertStatements:OmitInertStatements();break;
      case Pass::kInertOperands:ElideInertOperands();break;
      case Pass::kStorage:Coalesce();break;
    }
    if(changes_.Domains().Intersects({RecoveryDomain::kStorage})) {
      if (const auto normalized = NormalizeBindingProjection(tree_.symbols.size(), plan_.aliases, plan_.storage)) {
        EditTable<RecoveryField::kAliases>(normalized->aliases);
        EditTable<RecoveryField::kStorage>(normalized->storage);
      }
    }
    RequireTree(WritableDomains(pass).Contains(changes_.Domains()),TreeStructureError::kOwnership);
    RequireTree((schedule_.Revision().value!=before.value)==!changes_.Empty(),TreeStructureError::kOwnership);
    progress_->Accept(changes_.Entries(),grammar);
    const bool changed=schedule_.Finish();
    cost_.commits+=changed;
    if(committed_projection_) {
      RequireTree(changed&&!facts_,TreeStructureError::kOwnership);
      facts_.emplace(schedule_.Revision());
      facts_->projection=std::move(committed_projection_);committed_projection_.reset();
    }
    if(worklist_)worklist_->Changed(changes_.Domains());
    return changed;
  }
  template<RecoveryField field,class Value>
  void Edit(typename RecoveryFieldTraits<field>::Site site,Value value) {
    changes_.Write<field>(plan_,site,std::move(value),[&]{BeginCommit();});
  }
  template<RecoveryField field,class Values>
  void EditTable(const Values& values) {
    changes_.WriteTable<field>(plan_, values, [&]{BeginCommit();});
  }
  void SetDeclarationKind(StmtId statement,abcd::source::DeclarationKind kind) {
    auto declaration=*plan_.statements[statement.value];declaration.declaration=kind;
    Edit<RecoveryField::kDeclarationKinds>(statement,declaration);
  }
  void BeginCommit() {
    (void)schedule_.Commit(changes_.Domains());
    // Spelling and cached grammar indices leave completed initialization,
    // ownership, and retained writes unchanged. Transport the current facts
    // without permitting reads during commit. A later semantic edit in the
    // same batch still invalidates them.
    if(RecoveryDomains{RecoveryDomain::kGrammar}.Contains(changes_.Domains())) {
      if(facts_)facts_->revision=schedule_.Revision();
      return;
    }
    if (facts_ && facts_->projection) {
      facts_->analyses.reset();
      kind_scratch_.Retire(*facts_->projection);
    }
    facts_.reset();
  }
  void RequireAnalysis() const {schedule_.RequireAnalysis();}
  struct DeclarationCandidate {
    DeclarationSite site;
    ExprId assignment;
    FlowPoint completion;
  };
  std::pmr::vector<std::optional<DeclarationCandidate>> DeclarationCandidates(PhaseArena& scratch) const {
    std::pmr::vector<std::optional<DeclarationCandidate>> candidates{&scratch};
    bool candidate=false;
    for(const auto& use:uses_) {
      if (use.declaration && !use.escaped && !use.generation_storage) { candidate=true; break; }
    }
    if(!candidate)return candidates;
    const auto& flow=CurrentFlow();
    const auto& expressions=AnalyzeExpressions();
    {
      const FlowDominance* order = nullptr;
      std::optional<SymbolId> single;
      for(const auto& definition:flow.definitions) {
        const auto& use=uses_[definition.binding.value];
        if(!use.declaration || use.escaped || use.generation_storage || !definition.write ||
            flow.bindings[definition.binding.value].initialization==FlowDefinitionKind::kInitializer ||
            !expressions.normal_stores[definition.write->value])continue;
        // Declaration spelling needs an owned whole-statement assignment (or a
        // supported native for declarator), not a write nested in another use.
        // This is the printer's declaration extent, not a CFG layout premise.
        const auto discarded=flow.events[definition.point.value].discarded;
        if(!discarded)continue;
        const auto statement=flow.discarded[discarded->value].statement;
        const auto owner=declaration_containers_[statement.value];
        const auto* effect=std::get_if<ExpressionStmt>(&tree_.statements[statement.value].statement);
        if(!owner || !effect || expressions.roots[effect->expression.value]!=*definition.write)continue;
        const DeclarationCandidate choice{{statement,*owner},*definition.write,definition.point};
        if (candidates.empty()) candidates.resize(uses_.size());
        auto& selected=candidates[definition.binding.value];
        if (!single) {
          single = definition.binding;
          selected = choice;
          continue;
        }
        if (!order) order = &CurrentFacts().Placement().order;
        const auto position=order->Tree().nodes[definition.point.value].begin;
        const auto previous=selected?order->Tree().nodes[selected->completion.value].begin:0;
        // An ancestor precedes its descendants in dominator preorder. A valid
        // initializer must dominate every write, including other candidates;
        // therefore only the earliest candidate can satisfy all references.
        // Prefer reachable candidates; unreachable syntax has no order demand.
        if(!selected || (position && (!previous || position<previous)))
          selected=choice;
      }
      // A single completion needs no new tree. Use the existing proof
      // when available, otherwise search for a bypass.
      if (single && !order) order = CurrentFacts().ExistingDominance();
      // Several completions share one dominator tree and its preorder.
      if (!order) {
        if (single) {
          auto& selected = candidates[single->value];
          if (HasReferenceBypassing(flow, *single, selected->completion)) selected.reset();
        }
        return candidates;
      }
      for(const auto& reference:flow.references) {
        auto& selected=candidates[reference.binding.value];
        if(selected && order->Tree().nodes[reference.point.value].begin &&
            !order->Dominates(selected->completion,reference.point))selected.reset();
      }
    }
    // Only stable occurrence IDs enter the independent proposal.
    return candidates;
  }
  void Declarations(DeclarationPlacement placement) {
    RequireAnalysis();
    PhaseArena scratch;
    const auto candidates=DeclarationCandidates(scratch);
    std::span<const BindingExtent> extents;
    const RecoveryFlow* flow = nullptr;
    std::pmr::vector<DeclarationEdit> proposed{&scratch};
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      const auto& use = uses_[i];
      if(!use.declaration || use.generation_storage)continue;
      std::optional<DeclarationSite> site;std::optional<ExprId> assignment;
      if(use.escaped) {
        // Transitional capture proof: child-cell observations are not fully
        // represented in shared flow. Preserve the original admission and
        // cell activation; never narrow an escaping cell into a new loop cell.
        if(!use.legacy_initializer || use.module_alias)continue;
        const auto statement=*use.legacy_initializer;
        const auto container=declaration_containers_[statement.value];
        const auto& effect=std::get<ExpressionStmt>(tree_.statements[statement.value].statement);
        if(!container || use.first!=effect.expression)continue;
        const auto* owner=std::get_if<BlockStmt>(&tree_.statements[container->value].statement);
        if(!owner || owner->scope!=tree_.symbols[i].scope)continue;
        site=DeclarationSite{statement,*container};assignment=effect.expression;
      } else if(!candidates.empty() && candidates[i]) {
        const auto& selected = candidates[i];
        site=selected->site;assignment=selected->assignment;
      }
      if(!site || loops_.initializer_owners[site->statement.value].has_value()!=(placement==DeclarationPlacement::kLoop))
        continue;
      if (!flow) flow = &CurrentFlow();
      // This grammar action moves a declaration to its later write. The
      // existing initializer and the lexical extent each retain their own check.
      const auto& binding = flow->bindings[i];
      if (!binding.declaration || binding.initialization == FlowDefinitionKind::kInitializer) continue;
      if (use.escaped) {
        if (!LegacyConfined(use,site->container)) continue;
      } else {
        if (extents.empty()) extents = RetainedExtents();
        if (!Confined(extents[i],site->container)) continue;
      }
      // Final declaration spelling consumes later writes.
      proposed.push_back({*site,
          {SymbolId{static_cast<std::uint32_t>(i)}, *assignment, DeclarationKind::kLet},*binding.declaration});
    }
    // A native for initializer declares a single suffix. Choose it when
    // semantic root edits have settled, so retiring original declarations
    // cannot leave a live prefix assignment without its cell.
    if (proposed.empty()) return;
    const auto count = proposed.size();
    std::pmr::vector<std::uint8_t> prefix{&scratch};
    if(placement==DeclarationPlacement::kLoop) {
      prefix.resize(plan_.statements.size());
      [&] {
        PhaseArena trial_memory;
        std::pmr::vector<std::optional<BindingInitializer>> trial(
            plan_.statements.begin(), plan_.statements.end(), &trial_memory);
        for(std::size_t i=0;i<count;++i){trial[proposed[i].previous.value].reset();trial[proposed[i].site.statement.value]=proposed[i].initializer;}
        auto candidate=BindingPlanView{plan_};candidate.statements=trial;
        const auto entries=LoopDeclarationsFor(candidate);
        for(const auto& entry:entries.entries){if(!entry.loop)prefix[entry.statement.value]=1;}
      }();
    }
    std::size_t accepted=count;
    if (!prefix.empty()) {
      accepted=0;
      for(std::size_t i=0;i<count;++i) {
        if(!prefix[proposed[i].site.statement.value])proposed[accepted++]=proposed[i];
      }
    }
    if(!accepted)return;
    // All placements are one source proposal. Rebuild grammar, allocations,
    // initialization and lookup together before changing any committed facet.
    // A rejected whole batch retains the original representation; dropping
    // members of a validated namespace would require another full proof.
    const auto edits=std::span<const DeclarationEdit>{proposed}.first(accepted);
    auto projection=CheckDeclarationProposal(edits);
    if(!projection)return;
    for(const auto& edit:edits) {
      changes_.WriteIndexed<RecoveryField::kDeclarationSites>(declaration_sites_,edit.initializer.symbol,
          edit.site,[&]{BeginCommit();});
      // Retire the current lexical completion, which may itself have moved in
      // an earlier round. The original placeholder no longer owns this unit.
      Edit<RecoveryField::kDeclarations>(edit.previous,std::nullopt);
      Edit<RecoveryField::kDeclarations>(edit.site.statement,edit.initializer);
      DiscardDeclaration(edit.previous);
    }
    // The trial above describes this complete transaction, including identical
    // retirement and loop-entry adaptation. Transfer its immutable owner only
    // after every edit; the runner stamps it with the committed revision.
    committed_projection_=std::move(projection);
  }
  std::optional<RecoveryProjection> CheckDeclarationProposal(std::span<const DeclarationEdit> edits) const {
    const auto& current=CurrentFlow();
    RetainFacts({});
    std::optional<RecoveryProjection> accepted;
    [&] {
      PhaseArena scratch;
      auto view = BindingPlanView{plan_};
      std::pmr::vector<std::optional<BindingInitializer>> statements(
          view.statements.begin(), view.statements.end(), &scratch);
      std::pmr::vector<std::optional<DeclarationSite>> sites(
          declaration_sites_.begin(), declaration_sites_.end(), &scratch);
      std::pmr::vector<std::uint8_t> omitted(view.omitted.begin(), view.omitted.end(), &scratch);
      std::pmr::vector<std::optional<DeclarationValue>> values(&scratch);
      std::pmr::vector<std::optional<DeclarationCompletion>> completions(&scratch);
      std::pmr::vector<std::uint8_t> moved(uses_.size(), &scratch);
      for(const auto& edit:edits) {
        const auto binding=edit.initializer.symbol;
        statements[edit.previous.value].reset();
        statements[edit.site.statement.value]=edit.initializer;sites[binding.value]=edit.site;
        const auto i = edit.previous.value;
        auto value = view.declaration_values[i];
        auto completion = view.declaration_completions[i];
        RetireDeclaration(omitted[i], value, completion);
        WriteTrialRow(view.declaration_values, values, i, value);
        WriteTrialRow(view.declaration_completions, completions, i, completion);
        // The existing captured-cell prerequisite remains transitional: this
        // ordinary-unit proof does not certify closure cell reconstruction.
        if(!uses_[binding.value].escaped)moved[plan_.Storage(binding).value]=1;
      }
      view.statements=statements;view.omitted=omitted;
      // This overlay changes only statement placement and retirement. All
      // expression fields still borrow plan_ under the current revision.
      const DeclarationExpressionSource source{tree_, plan_, CurrentProjection().expressions,
          value_equations_, std::span<const ExprId>(completions_).first(completion_count_)};
      auto prepared = TryBuildProjectedFlow(view, sites, {}, &source);
      // The previous declaration placement has a committed proof. A new
      // throw or bypass between a snapshot and its expression rejects this
      // transaction before any declarations or revision facts are changed.
      if (!prepared) return;
      auto& trial = *prepared;
      for(const auto& edit:edits) {
        const auto& binding=trial.flow.bindings[plan_.Storage(edit.initializer.symbol).value];
        if(binding.declaration!=edit.site.statement)return;
      }
      // Trial publication already solved lexical reads together with value,
      // effect and completion dependencies. Never reconstruct a second proof
      // here; statement and expression reads share the event certificate.
      for(const auto& reference:trial.flow.references) {
        if(moved[reference.binding.value] && reference.kind==FlowReferenceKind::kRead &&
            trial.flow.events[reference.point.value].read_completion!=FlowReadCompletion::kInitialized)return;
      }
      std::pmr::vector<SourceNameQuery> queries(&scratch);
      RequireTree(trial.flow.references.size()<=std::numeric_limits<std::size_t>::max()-trial.flow.names.size(),TreeStructureError::kResourceLimit);
      queries.resize(trial.flow.references.size()+trial.flow.names.size());std::size_t at=0;
      for(const auto& reference:trial.flow.references){queries[at++]={reference.binding,reference.owner};}
      for(const auto& name:trial.flow.names){queries[at++]={name.name,name.owner};}
      const auto original_names=ResolveNames(current,queries);
      const auto trial_names=ResolveNames(trial.flow,queries);
      for(std::size_t i=0;i<queries.size();++i) {
        const auto* binding=std::get_if<SymbolId>(&queries[i].name);
        if((binding&&moved[binding->value]) || original_names[i]==SourceNameResolution::kResolved)
          if(trial_names[i]!=SourceNameResolution::kResolved)return;
      }
      accepted=std::move(trial);
    }();
    // All borrowed views and trial scratch are destroyed. An accepted joint
    // product remains owned until exact commit; a rejected one retains nothing.
    return accepted;
  }
  void DeclarationKinds() {
    const auto eligible=[&](std::size_t statement) {
      if(!plan_.statements[statement] || plan_.omitted[statement])return false;
      if(plan_.statements[statement]->declaration==DeclarationKind::kConst)return false;
      // Native for declarators share one grammar-level let keyword. Leave that
      // group to LoopDeclarations; this pass finalizes standalone declarations.
      if(loops_.initializer_owners[statement])return false;
      const auto root=plan_.Storage(plan_.statements[statement]->symbol);
      return uses_[root.value].private_storage && !uses_[root.value].escaped;
    };
    bool candidate=false;
    for(std::size_t i=0;i<plan_.statements.size();++i){candidate |= eligible(i);}
    if(!candidate)return;
    const auto& flow=CurrentFlow();const auto& expressions=AnalyzeExpressions();
    PhaseArena pass_rows;
    std::pmr::vector<std::size_t> writes{&pass_rows};std::pmr::vector<std::optional<ExprId>> initializers{&pass_rows};
    writes.resize(uses_.size());initializers.resize(uses_.size());
    for(const auto& reference:flow.references) {
      if(reference.kind==FlowReferenceKind::kWrite)++writes[reference.binding.value];
    }
    for(const auto& definition:flow.definitions) {
      if(definition.kind==FlowDefinitionKind::kInitializer)
        initializers[definition.binding.value]=definition.write;
    }
    std::pmr::vector<StmtId> proposed{&pass_rows};proposed.resize(plan_.statements.size());std::size_t count=0;
    for(std::size_t i=0;i<plan_.statements.size();++i) {
      if(!eligible(i))continue;
      const auto& declaration=*plan_.statements[i];const auto root=plan_.Storage(declaration.symbol);
      if(writes[root.value]==1 && initializers[root.value]==expressions.roots[declaration.assignment.value])
        proposed[count++]={static_cast<std::uint32_t>(i)};
    }
    // This changes only declaration spelling after the storage/lifetime plan
    // is final. No initializer, write, scope or evaluation is removed here.
    for(std::size_t i=0;i<count;++i) {
      SetDeclarationKind(proposed[i],abcd::source::DeclarationKind::kConst);
    }
  }
  LoopDeclarations LoopDeclarationsFor(BindingPlanView candidate) const {
    RequireAnalysis();
    schedule_.RequireFact(RecoveryFact::kLoopEntries);
    const auto planned=PlanLoopDeclarations(loops_,candidate,original_declarations_);
    if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
    auto delta=std::get<LoopDeclarations>(std::move(planned));
    return delta;
  }
  void ProjectLoopDeclarations() {
    RequireAnalysis();
    if(loops_.initializer_roots.empty())return;
    const auto delta=LoopDeclarationsFor(plan_);
    // The final declaration trial and grammar publication share the same
    // projected roots. A proposed cell must survive that trial before its
    // previous declaration is retired.
    RequireTree(delta.demoted.empty(),TreeStructureError::kOwnership);
    if(delta.starts.empty() && delta.declarators.empty())return;

    for(const auto& start:delta.starts){Edit<RecoveryField::kLoopDeclarations>(start.loop,start.first);}
    for(const auto& declarator:delta.declarators) {
      SetDeclarationKind(declarator.initializer,abcd::source::DeclarationKind::kLet);
      DiscardDeclaration(declarator.declaration);
    }
  }
  void ElideInertOperands() {
    // Comma discards its left value. Shared completion/effect facts, including
    // TDZ, coercion and suspension, decide elision before downstream liveness.
    // A logical operand is discarded only when the joint control domain proves
    // it cannot execute. Consume canonical equations and shared domains; never
    // guess from a literal/sequence shape. Keep all left evaluation and value.
    // Replacement preserves GetValue and suppresses NamedEvaluation. Printer
    // consumes this decision and only projects the removed origin ranges.
    // Overrides cannot introduce a sequence or a logical equation. Keep
    // method order and recheck the current plan before consuming any facts.
    const auto first = std::ranges::find_if(operand_sites_, [&](ExprId id) {
      return !plan_.replacements[id.value];
    });
    if (first == operand_sites_.end()) return;
    const auto& facts=AnalyzeExpressions();
    const auto& flow=CurrentFlow();
    struct OperandElision { ExprId expression,value; };
    PhaseArena operand_rows;
    std::pmr::vector<OperandElision> proposed{&operand_rows};
    proposed.reserve(static_cast<std::size_t>(operand_sites_.end() - first));
    const RecoveryExpressionInput input{plan_, value_equations_,
        std::span<const ExprId>(completions_).first(completion_count_), original_, {},
        method_ ? method_->Order() : nullptr};
    {
      std::pmr::vector<std::uint8_t> retained{&operand_rows};
      const bool has_retained = !flow.original_evaluation_demand.empty() ||
          !flow.stage_boundaries.empty() || !flow.result_stage_boundaries.empty();
      const auto propose = [&](ExprId site, ExprId kept, ExprId discarded) {
        if (has_retained) {
          // A constant branch result can make one arm unreachable. Its
          // original stage/evaluation correspondence is still needed by the
          // next projection unless an independent proof retires that port.
          if (retained.empty()) IndexRetainedRecoverySubtrees(tree_, input, flow, retained);
          if (retained[discarded.value]) return;
        }
        proposed.push_back({site, kept});
      };
      for (auto it = first; it != operand_sites_.end(); ++it) {
        const auto id = *it;
        const auto i = id.value;
        if (plan_.replacements[i]) continue;
        const auto equation = ProjectedRecoveryEquation(input, id);
        if (const auto* logical = std::get_if<FlowLogicalValue>(&equation)) {
          RequireTree(logical->left.value < flow.normal_truths.size(), TreeStructureError::kOwnership);
          const auto left = flow.normal_truths[logical->left.value];
          if (!left.Empty() && (left & LogicalRightDomains(logical->operation)).Empty())
            propose(id, logical->left, logical->right);
          continue;
        }
        const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[i].expression);
        if (!sequence) continue;
        if (facts.evaluations[sequence->left.value] == ExpressionEvaluation::kInert)
          propose(id, sequence->right, sequence->left);
        else if (facts.evaluations[sequence->right.value] == ExpressionEvaluation::kInert &&
            flow.value_uses[i] == FlowValueUse::kDiscarded)
          propose(id, sequence->left, sequence->right);
      }
    }
    for(const auto& edit : proposed) {
      Edit<RecoveryField::kReplacements>(edit.expression,edit.value);
    }
  }
  void ProjectStatementValues() {
    const auto& facts=CurrentStatements();const auto& flow=CurrentFlow();
    struct Proposal {StmtId statement;ExprId value;};
    PhaseArena scratch;
    std::pmr::vector<Proposal> proposed{&scratch};
    for(const auto id:flow.statement_order) {
      const auto& statement=*flow.statement_semantics[id.value];
      if(statement.entry_value&&!plan_.statement_values[id.value]&&facts.rows[id.value].residual.Inert())
        proposed.push_back({id,*statement.entry_value});
    }
    for(const auto& edit:proposed) Edit<RecoveryField::kStatementValues>(edit.statement,edit.value);
  }
  void OmitInertStatements() {
    const auto& facts = CurrentStatements();
    const auto& flow = CurrentFlow();
    PhaseArena scratch;
    std::pmr::vector<StmtId> omitted{&scratch};
    for (const auto id : flow.statement_order) {
      // Grammar retention is independent of observable computation.
      if (flow.statement_semantics[id.value]->retention == FlowStatementRetention::kOptional &&
          facts.rows[id.value].full.Inert()) omitted.push_back(id);
    }
    // Edits invalidate the borrowed projection. Publish only after traversal.
    for (const auto statement : omitted) Edit<RecoveryField::kOmissions>(statement, 1);
  }
  std::size_t ProjectionCapacity() {
    RequireTree(cells_.captures.size()<=std::numeric_limits<std::size_t>::max()-tree_.expressions.size(),TreeStructureError::kResourceLimit);
    return tree_.expressions.size()+cells_.captures.size();
  }
  struct SnapshotOperandMove {
    SnapshotMove move;
    FlowSnapshotOperand operand;
    StmtId source_owner, destination;
  };
  std::size_t CollectSnapshotOperandMoves(const RecoveryFlow& flow,
      std::pmr::vector<SnapshotOperandMove>& candidates, std::span<SnapshotMove> moves,
      std::span<StmtId> source_owners, std::pmr::vector<SourceRetentionDemand>& dependencies) {
    if (candidates.empty()) return 0;
    PhaseArena snapshot_rows;
    std::pmr::vector<std::size_t> order{&snapshot_rows};
    order.resize(tree_.statements.size());
    for (std::size_t i = 0; i < flow.statement_order.size(); ++i) {
      order[flow.statement_order[i].value] = i;
    }
    std::ranges::sort(candidates, [&](const auto& a, const auto& b) {
      return std::pair{a.destination, order[a.operand.initializer.value]} <
          std::pair{b.destination, order[b.operand.initializer.value]};
    });
    std::pmr::vector<FlowSnapshotOperand> sequence{&snapshot_rows};
    std::pmr::vector<std::uint8_t> visits{&snapshot_rows};
    sequence.resize(candidates.size());
    visits.resize(flow.events.size());
    std::pmr::vector<std::optional<FlowPoint>> writes(flow.bindings.size(), &snapshot_rows);
    RequireTree(candidates.size() <= std::numeric_limits<std::size_t>::max() / 2,
                TreeStructureError::kResourceLimit);
    dependencies.resize(candidates.size() * 2);
    std::size_t count = 0, dependency_count = 0;
    for (std::size_t begin = 0; begin < candidates.size();) {
      auto end = begin;
      bool pattern_owned = false;
      do {
        // Iterator protocol values have no standalone expression syntax.
        // The array pattern plan owns the entire target preparation group,
        // including key effects before Step and Set after Step. Only the
        // existing single-value transport has a pattern consumer certificate.
        const auto value = candidates[end].operand.value;
        pattern_owned |= std::holds_alternative<ArrayPatternExpr>(tree_.expressions[value.value].expression);
        sequence[end - begin] = candidates[end].operand;
        ++end;
      } while (end < candidates.size() && candidates[end].destination == candidates[begin].destination);
      if (!pattern_owned && ProveSnapshotOperandOrder(flow, std::span(sequence).first(end - begin), visits, writes)) {
        for (auto i = begin; i < end; ++i) {
          const auto& candidate = candidates[i];
          if (i != begin) {
            const auto before = candidates[i - 1].move.binding;
            const auto after = candidate.move.binding;
            dependencies[dependency_count++] = {before, after};
            dependencies[dependency_count++] = {after, before};
          }
          moves[count] = candidate.move;
          source_owners[count++] = candidate.source_owner;
        }
      }
      begin = end;
    }
    dependencies.resize(dependency_count);
    return count;
  }
  void ForwardSnapshots() {
    const auto eligible=[&](std::size_t i) {
      const auto& use=uses_[i];
      return use.private_storage && use.declaration && !use.RetainsStorage() &&
          !use.escaped && !plan_.aliases[i] && !plan_.literals[i];
    };
    bool candidate=false;
    for(std::size_t i=0;i<uses_.size();++i){candidate |= eligible(i);}
    if(!candidate)return;
    const auto& flow=CurrentFlow();
    const auto& coverage = CurrentAnalyses(RecoveryFact::kLiveness).Coverage();
    PhaseArena pass_rows;
    std::pmr::vector<const FlowDefinition*> definitions{&pass_rows};
    definitions.resize(uses_.size());
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      const auto& definition=flow.definitions[i];
      if(coverage.definitions[i] && definition.value && (definition.write || definition.declaration) &&
          (definition.kind==FlowDefinitionKind::kAssignment||definition.kind==FlowDefinitionKind::kInitializer))
        definitions[definition.binding.value]=&definition;
    }
    std::pmr::vector<const FlowReference*> reads{&pass_rows}, stores{&pass_rows};
    std::pmr::vector<std::size_t> counts{&pass_rows}, write_counts{&pass_rows};
    std::pmr::vector<std::uint8_t> bound{&pass_rows};
    std::pmr::vector<std::optional<StmtId>> scope_containers{&pass_rows}, environments{&pass_rows};
    reads.resize(uses_.size()); counts.resize(uses_.size());
    stores.resize(uses_.size());write_counts.resize(uses_.size());
    for(const auto& reference:flow.references) {
      switch(reference.kind) {
        case FlowReferenceKind::kRead:
          ++counts[reference.binding.value];reads[reference.binding.value]=&reference;break;
        case FlowReferenceKind::kWrite:
          ++write_counts[reference.binding.value];
          stores[reference.binding.value]=&reference;
          break;
      }
    }
    // Must execute the same next observation on every completion path. The
    // shared solver accounts for effects, state, exits and transparent cycles;
    // original statement counts/linear epochs no longer decide motion.
    std::optional<FlowMotion> motion;
    const auto pairing=[&]() -> const FlowMotion& {
      RequireAnalysis();
      // A refresh may have no single-definition/read candidate after storage
      // sharing. Build the common motion proof lazily, once per unchanged pass.
      if(!motion) {
        auto analyzed=AnalyzeFlowMotion(flow,CurrentLiveness());
        if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
        motion=std::get<FlowMotion>(std::move(analyzed));
      }
      return *motion;
    };
    std::pmr::vector<SnapshotMove> proposed{&pass_rows};
    std::pmr::vector<SnapshotOperandMove> operands{&pass_rows};
    std::size_t operand_count = 0;
    std::pmr::vector<StmtId> source_owners{&pass_rows};source_owners.resize(uses_.size());
    proposed.resize(uses_.size());std::size_t count=0;
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      // Count retained writes in the same projection as read coverage and
      // motion. Original Scan counts include stores eliminated by earlier
      // passes; they cannot decide single-definition snapshot recovery.
      if(!eligible(i) || counts[i]!=1 || write_counts[i]!=1 || !definitions[i])continue;
      const auto& definition=*definitions[i];
      // Removing PutValue must preserve its own completion, not just the
      // moved RHS. Shared write effects prove initialized writable storage;
      // lexical initialization is a separate, non-PutValue definition kind.
      if(definition.kind==FlowDefinitionKind::kAssignment && definition.effect!=FlowWriteEffect::kInert)continue;
      // The family proof assigned this creation a module declaration owner.
      // A later read can take the local's value but cannot host that declaration.
      if (const auto* created = std::get_if<ClassExpr>(&tree_.expressions[definition.value->value].expression);
          created && created->definition && created->definition->sendable_module_declaration) continue;
      const auto read=std::get<ExprId>(reads[i]->site);
      // A derived bare return keeps its receiver operand for correspondence.
      // It has no emitted read that could execute a transported initializer.
      if (const auto owner = reads[i]->owner) {
        const auto* completion = std::get_if<ReturnStmt>(&tree_.statements[owner->value].statement);
        if (completion && completion->implicit_receiver && completion->value == read) continue;
      }
      // Array rest collection expands into statements. Preserve both the
      // collection result and its acquired iterator record at their owners.
      const auto* pattern=std::get_if<ArrayPatternExpr>(&tree_.expressions[definition.value->value].expression);
      if ((pattern && pattern->action == analysis::PatternAction::kCollectRest) ||
          std::ranges::binary_search(rest_record_reads_, read)) continue;
      if(!stores[i])continue;
      const auto owner=definition.write?stores[i]->owner:definition.declaration;
      if(!owner)continue;
      // A deferred read cannot execute an eager initializer, even when its
      // local effect interval and use count allow ordinary snapshot motion.
      if (invocation_ && invocation_->prefix && (!reads[i]->owner ||
          invocation_->Contains(*owner) != invocation_->Contains(*reads[i]->owner))) continue;
      const auto statement=*owner;
      // Source occurrence removal must preserve its enclosing value. The
      // common adapter, not whole-statement syntax, proves a discarded result.
      // A lexical initializer has no separately observed assignment result.
      if(definition.write && definition.kind==FlowDefinitionKind::kAssignment &&
          flow.value_uses[definition.write->value]!=FlowValueUse::kDiscarded)continue;
      if (!stores[i]->exceptions || stores[i]->exceptions != reads[i]->exceptions) continue;
      const auto old_owner = ReferenceOwner(*stores[i]), new_owner = ReferenceOwner(*reads[i]);
      if (!old_owner || !new_owner) continue;
      const SnapshotMove move{SymbolId{static_cast<std::uint32_t>(i)}, *uses_[i].declaration,
          read, *definition.value, definition.write, statement, flow.bindings[i].declaration};
      const auto& paired=pairing();
      if(paired.next[stores[i]->point.value]!=reads[i]->point ||
          paired.previous[reads[i]->point.value]!=stores[i]->point) {
        const auto destination = reads[i]->owner;
        if (!destination) continue;
        const auto* field = std::get_if<ExpressionStmt>(&tree_.statements[destination->value].statement);
        const auto* receiver = std::get_if<ThisExpr>(&tree_.expressions[definition.value->value].expression);
        // Retain the separately proven fixed receiver of a native field.
        const bool fixed_receiver = receiver && receiver->owner == tree_.owner &&
            tree_.callable == CallableKind::kMethod && field &&
            std::holds_alternative<FieldDefinitionExpr>(tree_.expressions[field->expression.value].expression) &&
            AnalyzeExpressions().evaluations[definition.value->value] == ExpressionEvaluation::kInert;
        if (!fixed_receiver) {
          // A private initializer may supply an operand together with its
          // siblings. The common flow proof must preserve the entire sequence,
          // including exceptional exits and actual destination read order.
          if (count == 0 && definition.kind == FlowDefinitionKind::kInitializer &&
              definition.declaration == owner && definition.effect == FlowWriteEffect::kInert &&
              !uses_[i].named_creation && statement != *destination) {
            if (operands.empty()) operands.resize(uses_.size());
            operands[operand_count++] = {move,
                {statement, *definition.value, definition.point, reads[i]->point, *stores[i]->exceptions},
                *old_owner, *destination};
          }
          continue;
        }
      }
      source_owners[count]=*old_owner;
      proposed[count++]=move;
    }
    std::pmr::vector<SourceRetentionDemand> operand_dependencies{&pass_rows};
    if (count == 0 && operand_count) {
      operands.resize(operand_count);
      count = CollectSnapshotOperandMoves(flow, operands, proposed, source_owners, operand_dependencies);
    }
    if(!count)return;
    // Environment signatures are consumed only by actual motion proposals.
    // A failed/no-candidate refresh does not allocate or rebuild this index.
    bound.resize(tree_.statements.size());
    scope_containers.resize(tree_.scopes.size());
    environments.resize(tree_.statements.size());
    for (std::size_t i = 0; i < next_container_; ++i) {
      const auto id = container_order_[i];
      if (const auto* block = std::get_if<BlockStmt>(&tree_.statements[id.value].statement))
        scope_containers[block->scope.value] = id;
    }
    // Include both original lexical bindings and prospective native declarations.
    // Empty scopes have the same environment signature. This proves all names,
    // including free names of created closures, without a subtree walk per copy.
    for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
      const auto& use = uses_[i];
      if (use.declaration && (plan_.omitted[use.declaration->value] ||
          plan_.declaration_values[use.declaration->value])) continue;
      if (const auto owner = scope_containers[tree_.symbols[i].scope.value]) bound[owner->value] = 1;
    }
    for (std::size_t i = 0; i < plan_.statements.size(); ++i) {
      if (!plan_.statements[i]) continue;
      const auto& site=declaration_sites_[plan_.statements[i]->symbol.value];
      if(site)bound[site->container.value]=1;
    }
    for (std::size_t i = 0; i < next_container_; ++i) {
      const auto id = container_order_[i]; const auto parent = container_parents_[id.value];
      environments[id.value] = bound[id.value] || !parent ? id : environments[parent->value];
    }
    proposed.resize(count);
    std::pmr::vector<SnapshotSelection> selections{&pass_rows};selections.resize(count);
    std::fill(selections.begin(),selections.end(),SnapshotSelection::kForward);
    const auto prepare=[&]() {
      auto planned=PlanSnapshotProjection(plan_,proposed,selections,undefined_value_);
      if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
      auto delta=std::get<SnapshotProjection>(std::move(planned));
      return delta;
    };
    const auto verify = [&](const RecoveryProjection& trial) {
      std::pmr::vector<SourceNameQuery> queries{&pass_rows};
      RequireTree(trial.flow.references.size()<=std::numeric_limits<std::size_t>::max()-trial.flow.names.size(),TreeStructureError::kResourceLimit);
      queries.resize(trial.flow.references.size()+trial.flow.names.size());std::size_t size=0;
      for(const auto& reference:trial.flow.references) {
        const auto* expression=std::get_if<ExprId>(&reference.site);if(!expression)continue;
        if(trial.flow.expression_transports[expression->value])queries[size++]={reference.binding,reference.owner};
      }
      for(const auto& name:trial.flow.names) {
        if(trial.flow.expression_transports[name.site.value])queries[size++]={name.name,name.owner};
      }
      queries.resize(size);const auto resolved=ResolveNames(trial.flow,queries);
      // The indexed closure certifies this exact selected projection. A proof
      // inconsistency is a typed model error, never an optimistic subset commit.
      for(const auto resolution:resolved){RequireTree(resolution==SourceNameResolution::kResolved,TreeStructureError::kOwnership);}
    };
    const auto select = [&](const RecoveryProjection& trial) {
      const auto& projected=trial.flow;
      RequireTree(count <= std::numeric_limits<std::size_t>::max() - operand_dependencies.size(),
                  TreeStructureError::kResourceLimit);
      std::pmr::vector<SourceRetentionDemand> demands{&pass_rows};
      demands.resize(count + operand_dependencies.size());
      std::copy(operand_dependencies.begin(), operand_dependencies.end(), demands.begin());
      std::size_t demand_count = operand_dependencies.size();
      const auto retain=[&](SymbolId binding){demands[demand_count++]={binding,{}};};
      for(std::size_t i=0;i<count;++i) {
        const auto& action=proposed[i];const auto root=projected.expression_transports[action.value.value];
        if(!root){retain(action.binding);continue;}
        const auto owner=projected.ExpressionOwner(action.value);
        if(!owner||!statement_owners_[owner->value]){retain(*root);continue;}
        const auto environment=statement_owners_[owner->value];
        if(environments[source_owners[i].value]!=environments[environment->value]&&
            trial.expressions.lexical[action.value.value]==LexicalDependency::kEnclosingEnvironment)retain(*root);
      }
      demands.resize(demand_count);
      auto analyzed=PlanSnapshotRetention(flow,projected,proposed,demands);
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      auto retirement=std::get<SnapshotRetention>(std::move(analyzed));
      std::copy(retirement.selections.begin(),retirement.selections.end(),selections.begin());
    };
    // Selection starts from this exact immutable projection. Reuse it for
    // name verification when no move was restored; changed selections need
    // their own graph. Keep the syntax and scope checks in both routes.
    RetainFacts({});
    struct VerifiedSnapshot {
      SnapshotProjection delta;
      RecoveryProjection projection;
    };
    std::optional<VerifiedSnapshot> accepted;
    const auto check = [&](SnapshotProjection&& delta, RecoveryProjection&& trial) {
      verify(trial);
      // Each annotated read has a replacement, so the replacement alone also
      // invalidates carried original effects. The output index only relates
      // transported occurrences to the proposal for selection and name checks.
      auto& transports = trial.flow.expression_transports;
      std::vector<std::optional<SymbolId>>{}.swap(transports);
      return VerifiedSnapshot{std::move(delta), std::move(trial)};
    };
    std::size_t forwards = 0;
    {
      auto delta = prepare();
      auto prepared = TryBuildProjectedFlow(delta.View(plan_), declaration_sites_, delta.transported_reads);
      if (!prepared) return;
      auto& trial = *prepared;
      select(trial);
      forwards = std::count(selections.begin(), selections.end(), SnapshotSelection::kForward);
      if (forwards == selections.size())
        accepted.emplace(check(std::move(delta), std::move(trial)));
      else
        kind_scratch_.Retire(trial);
    }
    if (forwards == 0) return;
    if (!accepted) {
      auto delta = prepare();
      auto prepared = TryBuildProjectedFlow(delta.View(plan_), declaration_sites_, delta.transported_reads);
      if (!prepared) return;
      auto& trial = *prepared;
      accepted.emplace(check(std::move(delta), std::move(trial)));
    }
    accepted->delta.Publish(plan_, changes_, [&]{BeginCommit();});
    committed_projection_=std::move(accepted->projection);
  }
  std::vector<SourceNameResolution> ResolveNames(const RecoveryFlow& flow,std::span<const SourceNameQuery> queries) const {
    RequireAnalysis();auto analyzed=ResolveSourceNames(flow,queries);
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    auto result=std::get<SourceNameResults>(std::move(analyzed));
    return std::move(result.resolutions);
  }
  void PrepareBindingScopes() {
    original_binding_scopes_.resize(uses_.size());
    private_bindings_.resize(uses_.size());
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      private_bindings_[i] = PrivateDefinitionStorage(i);
      has_private_bindings_ |= private_bindings_[i] != 0;
      const auto scope = tree_.symbols[i].scope;
      const auto region = source_scope_regions_[scope.value];
      auto& binding = original_binding_scopes_[i];
      if (region) {
        binding = OriginalBindingScope{region};
        continue;
      }
      switch (tree_.scopes[scope.value].kind) {
        case ScopeKind::kClassInner:
          RequireTree(bool(tree_.class_scope), TreeStructureError::kScope);
          [[fallthrough]];
        case ScopeKind::kParameters:
        case ScopeKind::kFunctionSelf:
        case ScopeKind::kCaptures:
        case ScopeKind::kModule:
          binding = EnclosingBindingScope{};
          break;
        case ScopeKind::kFunctionBody:
        case ScopeKind::kBlock:
        case ScopeKind::kCatch:
          binding = UnmodeledBindingScope{};
          break;
        default:
          throw TreeStructureError::kScope;
      }
    }
  }
  RecoveryProjection BuildProjectedFlow(BindingPlanView candidate,
      std::span<const std::optional<DeclarationSite>> sites,
      std::span<const std::optional<SymbolId>> transported_reads={}) const {
    auto prepared = TryBuildProjectedFlow(candidate, sites, transported_reads);
    RequireTree(prepared.has_value(), TreeStructureError::kOwnership);
    return std::move(*prepared);
  }
  std::optional<RecoveryProjection> TryBuildProjectedFlow(BindingPlanView candidate,
      std::span<const std::optional<DeclarationSite>> sites,
      std::span<const std::optional<SymbolId>> transported_reads = {},
      const DeclarationExpressionSource* declaration = nullptr) const {
    RequireAnalysis();
    RequireTree(sites.size() == uses_.size() && method_.has_value(), TreeStructureError::kOwnership);
    // BuildCandidate consumes this overlay synchronously. Rebuild from
    // the original scopes even after a rejected proposal.
    auto& overlay = projected_scopes_;
    overlay.clear();
    for (std::size_t i = 0; i < sites.size(); ++i) {
      const auto& site = sites[i];
      if (!site || !candidate.statements[site->statement.value]) continue;
      if (overlay.empty()) {
        overlay = original_binding_scopes_;
      }
      overlay[i] = ProjectedBindingScope{SourceRegionId{site->container.value}};
    }
    const auto source_bindings = std::span<const SourceBindingScope>(
        overlay.empty() ? original_binding_scopes_ : overlay);
    const auto& layout = *source_layout_;
    LegacyFlowProjection projection{candidate.aliases,candidate.literals,candidate.replacements,
        candidate.omitted,{},{},candidate.statements,private_bindings_,
        candidate.storage,candidate.undefined_stores,candidate.declaration_values,candidate.declaration_completions,
        {layout.regions,layout.occurrences,source_bindings,source_shadows_,unique_spellings_,layout.spellings,layout.names,source_allocations_},candidate.read_literals,candidate.transports,transported_reads,candidate.read_bindings,stable_entries_,{},candidate.read_sources,candidate.statement_values,{},original_};
    projection.source_scopes.fixed_layout = &source_layout_;
    projection.loops=&loops_;projection.cells=&cells_;
    projection.checked_inputs = &method_->inputs;
    std::optional<LoopDeclarations> loop_declarations;
    std::optional<LoopEntryProjection> loop_entries;
    if(!loops_.initializer_roots.empty()) {
      if(original_&&!original_->object_rests.empty()) {
        auto planned=PlanLoopDeclarations(loops_,candidate,original_declarations_);
        if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
        loop_declarations=std::get<LoopDeclarations>(std::move(planned));
      } else loop_declarations=LoopDeclarationsFor(candidate);
      if(!loop_declarations->entries.empty()) {
        auto adapted=ProjectLoopEntryFlow(*loop_declarations,candidate.statements,candidate.declaration_completions,
            original_binding_scopes_,projection.source_scopes,loop_entry_occurrences_);
        if(const auto* error=std::get_if<TreeStructureError>(&adapted))throw *error;
        loop_entries=std::get<LoopEntryProjection>(std::move(adapted));
        candidate.statements=loop_entries->initializers;
        candidate.declaration_completions=loop_entries->completions;
        projection.source_scopes.bindings=loop_entries->bindings;
        projection.source_scopes.occurrences=loop_entries->occurrences;
        projection.source_scopes.loop_allocations=loop_entries->allocations;
        projection.source_scopes.loop_owners=loop_entries->owners;
      }
    }
    const RecoveryExpressionInput input{candidate,value_equations_,
        std::span<const ExprId>(completions_).first(completion_count_), original_, {},
        method_->Order(), &*method_};
    auto prepared = TryPrepareRecoveryProjection(tree_, projection, input, &kind_scratch_, declaration);
    if(const auto* error=std::get_if<TreeStructureError>(&prepared))throw *error;
    std::optional<RecoveryProjection> result;
    ++cost_.projections;
    if (const auto* rejected = std::get_if<UnpairedExceptionStages>(&prepared)) {
      cost_.nodes += rejected->nodes;
      cost_.edges += rejected->edges;
    } else {
      auto completed = std::get<RecoveryProjection>(std::move(prepared));
      cost_.nodes += completed.flow.events.size(); cost_.edges += completed.flow.ActiveEdgeCount();
      result = std::move(completed);
    }
    loop_entries.reset();loop_declarations.reset();
    overlay.clear();
    return result;
  }
  const RecoveryProjection& CurrentProjection() const {
    schedule_.RequireFact(RecoveryFact::kFlow);
    auto& facts=CurrentFacts();
    if(!facts.projection) {
      // Publish only the completed joint product. Publishing conservative
      // expressions first would let a later flow query change the precision
      // seen by an in-progress pass without advancing its revision.
      auto prepared=BuildProjectedFlow(plan_,declaration_sites_);
      if(!original_preferences_) {
        RequireTree(schedule_.Revision().value==0,TreeStructureError::kOwnership);
        // Immutable baseline analysis, not a plan edit or a reusable proof of
        // current equality/interference. Keep its ownership outside revision
        // caches: deleting a copy must not delete its storage preference.
        auto preferences=FindBindingPreferences(prepared.flow);
        if(const auto* error=std::get_if<TreeStructureError>(&preferences))throw *error;
        original_preferences_=std::get<BindingPreferences>(std::move(preferences));
      }
      facts.projection.emplace(std::move(prepared));
    }
    return *facts.projection;
  }
  const RecoveryFlow& CurrentFlow() const {return CurrentProjection().flow;}
  ProjectionAnalyses& CurrentAnalyses(RecoveryFact fact) const {
    // Residence never grants permission to query a fact in another pass.
    schedule_.RequireFact(fact);
    auto& facts = CurrentFacts();
    if (!facts.analyses) {
      (void)CurrentProjection();
      facts.analyses.emplace(detail::ProjectionInputs{
          *facts.projection, plan_, tree_, value_equations_, undefined_value_, cost_,
          FlowReadLayout::kEmittedReferences, &kind_scratch_.binding_buffers.paths, &kind_scratch_});
    }
    return *facts.analyses;
  }
  const FlowStatements& CurrentStatements() const {
    return CurrentAnalyses(RecoveryFact::kStatements).Statements();
  }
  const FlowLiveness& CurrentLiveness() const {
    return CurrentAnalyses(RecoveryFact::kLiveness).Liveness();
  }
  const FlowDemand& CurrentDemand() const {
    return CurrentAnalyses(RecoveryFact::kDemand).Demand();
  }
  bool PrivateDefinitionStorage(std::size_t i) const {
    const auto& use = uses_[i];
    const auto kind = tree_.symbols[i].kind;
    // A native field consumes an implicit receiver. Its explicit transport
    // can leave a lexical store even after correspondence proved the value.
    // Admit that closed storage to ordinary dead-definition analysis. The
    // common demand, initialization and exception checks still own elision.
    // The qualified original close determines which arm is reached, so
    // its projected flow cannot independently prove the selector writes dead.
    if (use.generation_storage && tree_.symbols[i].temporary == TemporaryReason::kPendingCompletion)
      return false;
    return !use.escaped && (kind == BindingKind::kCompilerTemporary ||
        (original_ && kind == BindingKind::kLocal && use.field_receiver_write &&
         use.declaration && !use.outside_body && !use.RetainsStorage()));
  }
  bool HasPrivateBindings() const { return has_private_bindings_; }
  void ElideDeadDefinitions() {
    // Source naming recovery preserves NamedEvaluation after an assignment is
    // projected to its RHS, but can require a naming envelope. Source resource
    // failures are excluded; identity, naming and reference proofs still apply.
    if(!HasPrivateBindings())return;
    const auto& flow=CurrentFlow();
    const auto& demand=CurrentDemand();
    auto proposed=PlanDefinitionElisions(flow,demand);
    if(const auto* error=std::get_if<TreeStructureError>(&proposed))throw *error;
    const auto& delta=std::get<DefinitionElisions>(proposed);
    if (delta.Empty()) return;
    // Compute retirement for the syntax that survives this edit. Keep only
    // owned actions for the next ordered pass. The flow, its demands and every
    // completion proof are invalidated normally on the first write.
    std::optional<std::vector<BindingElision>> retirement;
    auto planned = FindUnusedBindings(flow, demand, delta);
    if (auto* product = std::get_if<BindingElisions>(&planned)) {
      retirement.emplace(std::move(product->declarations));
    } else {
      // A large edit can leave too little scratch beside the old graph.
      // The next pass can run independently after that graph is released.
      const auto error = std::get<TreeStructureError>(planned);
      if (error != TreeStructureError::kResourceLimit) throw error;
    }
    for (const auto statement:delta.statements) {Edit<RecoveryField::kOmissions>(statement,1);}
    for(const auto& write:delta.writes) {
      std::visit([&](auto site) {
        using T=decltype(site);
        if constexpr(std::is_same_v<T,ExprId>) {
          RequireTree(write.value.has_value(),TreeStructureError::kOwnership);
          Edit<RecoveryField::kReplacements>(site,*write.value);
        } else {
          if(write.value)Edit<RecoveryField::kDeclarationValues>(site,DeclarationValue{*write.value,{}});
          else Edit<RecoveryField::kOmissions>(site,1);
          Edit<RecoveryField::kUndefinedStores>(site,std::nullopt);Edit<RecoveryField::kDeclarations>(site,std::nullopt);
          Edit<RecoveryField::kDeclarationCompletions>(site,std::nullopt);
        }
      },write.site);
    }
    for(const auto& value:delta.initial_values) {
      const auto& native=plan_.statements[value.statement.value];
      const auto declaration=native?native->declaration:tree_.symbols[value.binding.value].declaration;
      Edit<RecoveryField::kDeclarationCompletions>(value.statement,DeclarationCompletion{value.binding,value.evaluation,declaration});
    }
    if (!changes_.Empty()) retirement_ = std::move(retirement);
  }
  void DiscardDeclaration(StmtId statement) {
    auto omitted=plan_.omitted[statement.value];auto value=plan_.declaration_values[statement.value];
    auto completion=plan_.declaration_completions[statement.value];
    RetireDeclaration(omitted,value,completion);
    Edit<RecoveryField::kOmissions>(statement,omitted);
    Edit<RecoveryField::kDeclarationValues>(statement,value);
    Edit<RecoveryField::kDeclarationCompletions>(statement,completion);
  }
  void ElideUnusedBindings() {
    // The same naming/resource contract as dead-value projection applies.
    if(!HasPrivateBindings())return;
    auto retirement = std::exchange(retirement_, std::nullopt);
    if (!retirement) {
      const auto& flow = CurrentFlow();
      auto proposed = FindUnusedBindings(flow, CurrentDemand());
      if (const auto* error = std::get_if<TreeStructureError>(&proposed)) throw *error;
      auto delta = std::get<BindingElisions>(std::move(proposed));
      retirement.emplace(std::move(delta.declarations));
    }
    // The proposal owns its IDs. No facts are consulted after BeginCommit.
    // Required RHS GetValue stays at the original occurrence and handler;
    // no remaining syntax refers to a removed binding, including TDZ reads.

    for(const auto& action:*retirement) {
      if(!action.value)Edit<RecoveryField::kOmissions>(action.statement,1);
      else if(action.write)Edit<RecoveryField::kReplacements>(*action.write,*action.value);
      else Edit<RecoveryField::kDeclarationValues>(action.statement,DeclarationValue{*action.value,{}});
      Edit<RecoveryField::kDeclarations>(action.statement,std::nullopt);
      Edit<RecoveryField::kDeclarationCompletions>(action.statement,std::nullopt);
    }
  }
  void Coalesce() {
    const auto eligible = [&](SymbolId symbol) {
      const auto& use = uses_[symbol.value];
      return use.private_storage && !use.RetainsStorage() && use.declaration && MutableBinding(symbol) && !use.escaped && !use.outside_body &&
          !plan_.aliases[symbol.value] && !plan_.literals[symbol.value];
    };
    bool candidate = false;
    for (const auto& expression : tree_.expressions) {
      const auto* assignment = std::get_if<AssignmentExpr>(&expression.expression);
      if (!assignment) continue;
      const auto* target = std::get_if<SymbolTarget>(&assignment->target);
      // The RHS may be a forwarded copy chain. Affinity comes from the common
      // projected expression model, never from its original local syntax.
      candidate |= target && eligible(target->symbol);
    }
    for(const auto& statement:tree_.statements) {
      if(const auto* declaration=std::get_if<DeclarationStmt>(&statement.statement))
        candidate |= declaration->initializer && eligible(declaration->symbol);
    }
    if (!candidate) return;
    const auto& flow=CurrentFlow();
    const auto& liveness=CurrentLiveness();
    PhaseArena pass_rows;
    std::pmr::vector<BindingPreference> preferences{&pass_rows};
    preferences.resize(original_preferences_->pairs.size());
    for(std::size_t i=0;i<preferences.size();++i) {
      const auto pair=original_preferences_->pairs[i];
      preferences[i]={plan_.Storage(pair.first),plan_.Storage(pair.second)};
    }
    auto analyzed = FindBindingInterference(flow,liveness,preferences);
    if (const auto* error = std::get_if<TreeStructureError>(&analyzed)) throw *error;
    auto facts = std::get<BindingInterference>(std::move(analyzed));
    schedule_.RequireFact(RecoveryFact::kInitializations);
    auto& initialization_order = CurrentFacts().Placement();
    std::pmr::vector<StorageBinding> bindings{&pass_rows};bindings.resize(uses_.size());
    for(std::size_t i=0;i<bindings.size();++i) {
      const SymbolId symbol{static_cast<std::uint32_t>(i)};
      const auto& site=declaration_sites_[i];
      // Historical copy preferences cannot recreate retired source storage.
      // Every selected representative must still own a retained binding in
      // this projection, independently of the original declaration census.
      bindings[i].eligible=eligible(symbol)&&flow.binding_presence[i]==SourceBindingPresence::kRetained;
      bindings[i].unique_spelling=flow.bindings[i].unique_spelling;
      bindings[i].native_declaration=site&&plan_.statements[site->statement.value].has_value();
      if(const auto region=flow.BindingRegion(symbol))
        bindings[i].binding_region=flow.SourceRegions()[region->value];
      if(const auto point=initialization_order.declarations[i]) {
        const auto node=initialization_order.order.Tree().nodes[point->value];
        if(node.begin) {
          bindings[i].initialization_order=node.begin;
          bindings[i].initialized_region=CompletionRegion{node.begin,node.end};
        }
      }
    }
    // Representative choice consumes the same actual locations and completion
    // dominance as the later lifetime/initialization proofs. Aggregate each
    // coordinate domain once; do not walk a graph per slot or mix the domains.
    std::pmr::vector<StorageReference> name_references{&pass_rows};name_references.resize(flow.source_shadows.empty()?0:flow.references.size());
    std::size_t located=0;
    std::pmr::vector<StorageShadow> shadows{&pass_rows};shadows.resize(flow.source_shadows.size());
    for(std::size_t i=0;i<shadows.size();++i) {
      const auto& shadow=flow.source_shadows[i];
      shadows[i]={shadow.binding,shadow.region?std::optional{flow.SourceRegions()[shadow.region->value]}:std::nullopt};
    }
    for(const auto& reference:flow.references) {
      auto& binding=bindings[reference.binding.value];
      const auto completion=initialization_order.order.Tree().nodes[reference.point.value].begin;
      if(completion) {
        const CompletionRegion observed{completion,completion+1};
        if(binding.reachable_references)binding.reachable_references=CompletionRegion{
            std::min(binding.reachable_references->first,observed.first),std::max(binding.reachable_references->last,observed.last)};
        else binding.reachable_references=observed;
      }
      const auto position=reference.owner?flow.SourceOccurrences()[reference.owner->value]:std::nullopt;
      if(!position){binding.unlocated_reference=true;continue;}
      if(!flow.source_shadows.empty())name_references[located++]={reference.binding,*position};
      RequireTree(position->value<std::numeric_limits<std::size_t>::max(),TreeStructureError::kResourceLimit);
      const SourceRegion region{*position,{position->value+1}};
      if(binding.reference_region)binding.reference_region=SourceRegion{
          std::min(binding.reference_region->first,region.first),std::max(binding.reference_region->last,region.last)};
      else binding.reference_region=region;
    }
    auto coalesced=PlanStorageCoalescing(facts,bindings,{shadows,std::span<const StorageReference>{name_references}.first(located)});
    if(const auto* error=std::get_if<TreeStructureError>(&coalesced))throw *error;
    auto delta=std::get<StorageCoalescing>(std::move(coalesced));
    auto proposed=std::move(delta.storage);
    bool sharing=false;for(const auto root:proposed){sharing|=root.has_value();}
    if(!sharing)return;
    // Candidate storage asks additional states of the SAME immutable flow.
    // Query demand is distinct from a plan mutation or manual stale refresh.
    std::pmr::vector<LiveBinding> initialization_queries{&pass_rows};
    RequireTree(flow.references.size()<=std::numeric_limits<std::size_t>::max()-flow.definitions.size(),TreeStructureError::kResourceLimit);
    const auto occurrences=flow.references.size()+flow.definitions.size();
    RequireTree(occurrences<=std::numeric_limits<std::size_t>::max()-flow.references.size(),TreeStructureError::kResourceLimit);
    initialization_queries.resize(occurrences + flow.references.size());
    std::size_t queried=0;
    for(const auto& reference:flow.references) {
      if(const auto root=proposed[reference.binding.value]) {
        initialization_queries[queried++]={reference.point,*root};
        initialization_queries[queried++]={reference.point,reference.binding};
      }
    }
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      const auto& definition=flow.definitions[i];
      if(definition.kind!=FlowDefinitionKind::kUndefined||!liveness.live_definitions[i]||!definition.declaration)continue;
      if(const auto root=proposed[definition.binding.value])initialization_queries[queried++]={definition.point,*root};
    }
    auto candidate_initialized=AnalyzeFlowInitializationQueries(flow,std::span<const LiveBinding>{initialization_queries}.first(queried),
        std::move(initialization_order));
    if(const auto* error=std::get_if<TreeStructureError>(&candidate_initialized))throw *error;
    auto& candidate_initialization=std::get<FlowInitializations>(candidate_initialized);
    // Initialization preservation is member-local with fixed representatives.
    // Its owned actions remain valid if name/lifetime closure retains a subset;
    // there is no graph or plan mutation between these independent analyses.
    auto initialized=PlanStorageInitializations(flow,liveness,candidate_initialization,proposed);
    if(const auto* error=std::get_if<TreeStructureError>(&initialized))throw *error;
    const auto& initialization=std::get<StorageInitializations>(initialized);
    std::pmr::vector<SourceRetirement> candidates_mask{&pass_rows};
    std::pmr::vector<SourceRetirementQuery> references{&pass_rows};
    std::pmr::vector<SourceRetentionDemand> demands{&pass_rows};
    RequireTree(occurrences<=std::numeric_limits<std::size_t>::max()-proposed.size(),TreeStructureError::kResourceLimit);
    candidates_mask.resize(proposed.size());references.resize(occurrences);demands.resize(occurrences+proposed.size());
    std::size_t count=0,demand_count=0;
    for(std::size_t i=0;i<proposed.size();++i) {
      if(!proposed[i])continue;candidates_mask[i]=SourceRetirement::kProposed;
      if(initialization.blocked[i])demands[demand_count++]={SymbolId{static_cast<std::uint32_t>(i)},{}};
    }
    // All retained reads/writes survive storage sharing, including forwarded
    // RHSs and update halves. Their current semantic owners, not original arena
    // order, define lookup. Storage removal never makes an RHS read conditional.
    for(const auto& reference:flow.references) {
      const auto root=proposed[reference.binding.value];if(!root)continue;
      RequireTree(reference.owner.has_value(),TreeStructureError::kOwnership);
      references[count++]={{*root,reference.owner},reference.binding,{}};
      // New initialized storage cannot mask an original pre-initialization
      // access. Completion and lexical lifetime stay independent of spelling.
      if(!candidate_initialization.Completed(*root,reference.point)||
          !candidate_initialization.Completed(reference.binding,reference.point)||
          !flow.BindingInScope(*root,reference.owner))demands[demand_count++]={reference.binding,{}};
    }
    // Completed() has consumed the query-specific states. Return only the
    // topology and declaration anchors, never completion evidence.
    initialization_order = std::move(static_cast<FlowInitializationOrder&>(candidate_initialization));
    // A live undefined initialization becomes a write to the retained slot.
    // Check its actual declaration occurrence in the same final namespace;
    // keeping its old binding removes that proposed write without changing any
    // other member's independently proved initialization action.
    for(const auto& definition:flow.definitions) {
      const auto binding=definition.binding;const auto root=proposed[binding.value];
      if(definition.kind!=FlowDefinitionKind::kUndefined||!definition.declaration||!root||!initialization.stores[definition.declaration->value])continue;
      const auto statement=*definition.declaration;references[count++]={{*root,statement},binding,{}};
      if(!flow.BindingInScope(*root,statement))demands[demand_count++]={binding,{}};
    }
    references.resize(count);demands.resize(demand_count);
    auto names=AnalyzeSourceNameRetirement(flow,candidates_mask,references,demands);
    if(const auto* error=std::get_if<TreeStructureError>(&names))throw *error;
    auto retirement=std::get<SourceNameRetirement>(std::move(names));
    // Completion occurrences include recovered declarations, not just original
    // placeholders. Own every remap before commit; shared initialization/liveness
    // decides whether its undefined value needs a successful slot write.
    struct StorageCompletion {StmtId statement;std::optional<SymbolId> write;};
    std::pmr::vector<StorageCompletion> completions{&pass_rows};
    std::pmr::vector<std::optional<ExprId>> retained_values{&pass_rows};
    retained_values.resize(tree_.statements.size());
    // Storage renames definitions which still exist in the current model.
    // A retired initializer may retain only its RHS evaluation; consulting
    // the original declaration here would recreate its already-deleted store.
    for(const auto& definition:flow.definitions) {
      if(definition.declaration&&definition.value)
        retained_values[definition.declaration->value]=definition.value;
    }
    completions.resize(plan_.declaration_completions.size());std::size_t completion_count=0;
    for(std::size_t i=0;i<plan_.declaration_completions.size();++i) {
      const auto& completion=plan_.declaration_completions[i];
      if(!completion || completion->kind!=DeclarationCompletionKind::kInitialize ||
          !proposed[completion->binding.value] || retirement.presence[completion->binding.value]==SourceBindingPresence::kRetained)continue;
      completions[completion_count++]={StmtId{static_cast<std::uint32_t>(i)},initialization.stores[i]};
    }
    completions.resize(completion_count);
    for (std::size_t i = 0; i < proposed.size(); ++i) {
      if (!proposed[i] || retirement.presence[i]==SourceBindingPresence::kRetained) continue;
      const auto root = *proposed[i]; const auto& use = uses_[i];
      Edit<RecoveryField::kStorage>(SymbolId{static_cast<std::uint32_t>(i)},root);
      // Lifetime removal and value preservation are separate plan actions.
      if(!plan_.declaration_completions[use.declaration->value]) {
        if(initialization.stores[use.declaration->value])Edit<RecoveryField::kUndefinedStores>(*use.declaration,root);
        else if(const auto value=retained_values[use.declaration->value])
          Edit<RecoveryField::kDeclarationValues>(*use.declaration,DeclarationValue{*value,root});
        else DiscardDeclaration(*use.declaration);
      }
      if(const auto& site=declaration_sites_[i])Edit<RecoveryField::kDeclarations>(site->statement,std::nullopt);
      if(const auto& site=declaration_sites_[root.value];site && plan_.statements[site->statement.value])
        SetDeclarationKind(site->statement,abcd::source::DeclarationKind::kLet);
    }
    for(const auto& completion:completions) {
      if(completion.write) {
        auto retained=*plan_.declaration_completions[completion.statement.value];
        retained.binding=*completion.write;retained.kind=DeclarationCompletionKind::kAssignUndefined;
        Edit<RecoveryField::kDeclarationCompletions>(completion.statement,retained);
      }else DiscardDeclaration(completion.statement);
    }
  }
  bool MutableBinding(SymbolId symbol) const {return WritableRecoveryBinding(tree_,symbol);}
  void ElideStoredResults() {
    // This pass can only retire an extant assignment result or a retained
    // declaration-value target. An empty producer set needs no joint solve;
    // this is the same candidate census used below, not another proof gate.
    bool candidate=false;
    for(std::size_t at=0;at<completion_count_;++at) {
      const auto id=completions_[at];
      if(!plan_.replacements[id.value]&&!plan_.transports[id.value]&&
          std::holds_alternative<AssignmentExpr>(tree_.expressions[id.value].expression))candidate=true;
    }
    for(const auto& value:plan_.declaration_values){candidate|=value&&value->target.has_value();}
    if(!candidate)return;
    // The decision depends only on identities at successful completion.
    // Borrow that part of the current projection, or compute just identities
    // while no completion graph is needed for this revision.
    schedule_.RequireFact(RecoveryFact::kExpressions);
    const auto& facts = CurrentFacts();
    std::optional<RecoveryValueIdentities> local;
    std::span<const std::optional<SymbolId>> bindings;
    if (facts.projection || !original_preferences_) {
      bindings = AnalyzeExpressions().bindings;
    } else {
      const RecoveryExpressionInput input{plan_, value_equations_,
          std::span<const ExprId>(completions_).first(completion_count_), original_, {},
          method_ ? method_->Order() : nullptr};
      local = AnalyzeRecoveryValueIdentities(tree_, input);
      bindings = local->bindings;
    }
    PhaseArena declaration_rows;
    const auto replacements = PlanStoredResultElisions(bindings, declaration_rows);
    std::pmr::vector<StmtId> declaration_values{&declaration_rows};
    for(std::size_t i=0;i<plan_.declaration_values.size();++i) {
      const auto& value=plan_.declaration_values[i];
      if(value && value->target && bindings[value->value.value]==plan_.Storage(*value->target))
        declaration_values.push_back(StmtId{static_cast<std::uint32_t>(i)});
    }
    ApplyStoredResultElisions(replacements);
    for(const auto id : declaration_values) {
      auto value=*plan_.declaration_values[id.value];value.target.reset();
      Edit<RecoveryField::kDeclarationValues>(id,value);
    }
  }
  const ExpressionFacts& AnalyzeExpressions() const {
    schedule_.RequireFact(RecoveryFact::kExpressions);
    return CurrentProjection().expressions;
  }
  void IndexLiteralTexts() {
    // Intern equal UTF-16 values once, independent of projection revisions. Avoid rescanning long text
    // at each join.
    literal_texts_.resize(tree_.texts.size());
    PhaseArena pass_rows;
    std::pmr::vector<TextId> order{&pass_rows};order.resize(tree_.texts.size());
    for(std::size_t i=0;i<order.size();++i){order[i]={static_cast<std::uint32_t>(i)};}
    const auto compare=[&](TextId left,TextId right) {
      const auto& a=tree_.texts[left.value];const auto& b=tree_.texts[right.value];
      for(std::size_t i=0;i<std::min(a.size(),b.size());++i) {
        if(a[i]!=b[i])return a[i]<=>b[i];
      }
      return a.size()<=>b.size();
    };
    std::sort(order.begin(),order.end(),[&](TextId a,TextId b){return compare(a,b)<0;});
    std::optional<TextId> previous;
    for(const auto id:order) {
      literal_texts_[id.value]=previous&&compare(*previous,id)==0?literal_texts_[previous->value]:id;
      previous=id;
    }
  }
  void IndexValueEquations() {
    // Count once for exact storage. Literal IDs and operand sites follow
    // the same expression order as the immutable instruction equations.
    std::size_t primitives = 1;  // Empty lexical declaration initializes undefined.
    std::size_t sites = 0;
    for (const auto& entry : tree_.expressions) {
      primitives += std::holds_alternative<TreeLiteral>(entry.expression);
      sites += std::holds_alternative<SequenceExpr>(entry.expression) ||
               std::holds_alternative<LogicalExpr>(entry.expression);
    }
    RequireTree(primitives <= std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
    plan_.primitives.reserve(primitives);
    undefined_value_ = PrimitiveId{0};
    plan_.primitives.emplace_back(UndefinedLiteral{});
    operand_sites_.reserve(sites);
    value_equations_.reserve(tree_.expressions.size());
    for(std::size_t i=0;i<tree_.expressions.size();++i) {
      const auto& node=tree_.expressions[i].expression;
      if (const auto* pattern = std::get_if<ArrayPatternExpr>(&node)) {
        has_array_steps_ |= pattern->action == analysis::PatternAction::kStep;
        if (pattern->action == analysis::PatternAction::kCollectRest) {
          rest_record_reads_.push_back(pattern->operand);
        }
      }
      if (const auto* literal = std::get_if<TreeLiteral>(&node)) {
        const PrimitiveId id{static_cast<std::uint32_t>(plan_.primitives.size())};
        auto& value = plan_.primitives.emplace_back(*literal);
        if (auto* text = std::get_if<TextId>(&value)) *text = literal_texts_[text->value];
        value_equations_.emplace_back(FlowPrimitiveReference{id});
      } else if (const auto* read = std::get_if<SymbolExpr>(&node)) {
        value_equations_.emplace_back(FlowBindingValue{read->symbol});
      } else if (const auto* assignment = std::get_if<AssignmentExpr>(&node)) {
        value_equations_.emplace_back(FlowExpressionValue{assignment->value});
      } else if (const auto* sequence = std::get_if<SequenceExpr>(&node)) {
        value_equations_.emplace_back(FlowExpressionValue{sequence->right});
        operand_sites_.push_back(ExprId{static_cast<std::uint32_t>(i)});
      } else if (const auto* choice = std::get_if<ConditionalExpr>(&node)) {
        value_equations_.emplace_back(FlowChoiceValue{choice->condition,choice->consequent,choice->alternate});
      } else if (const auto* logical = std::get_if<LogicalExpr>(&node)) {
        value_equations_.emplace_back(FlowLogicalValue{logical->operation,logical->left,logical->right});
        operand_sites_.push_back(ExprId{static_cast<std::uint32_t>(i)});
      } else {
        value_equations_.emplace_back(UnknownFlowValue{});
      }
    }
    std::ranges::sort(rest_record_reads_, [&](ExprId a, ExprId b) { return a < b; });
  }
  const TreeLiteral& LiteralValue(PrimitiveId literal) const {return plan_.primitives[literal.value];}
  bool SameLiteral(PrimitiveId left,PrimitiveId right) const {return SamePrimitiveValue(LiteralValue(left),LiteralValue(right));}
  std::pmr::vector<std::optional<ExprId>> PlanStoredResultElisions(
      std::span<const std::optional<SymbolId>> bindings, PhaseArena& scratch) const {
    std::pmr::vector<std::optional<ExprId>> replacements{&scratch};
    for (std::size_t at = 0; at < completion_count_; ++at) {
      const auto id = completions_[at];
      if (plan_.replacements[id.value]||plan_.transports[id.value]) continue;
      const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[id.value].expression);
      // The result-binding fact is produced only for writable declarative
      // assignment targets. Missing identity is not evidence of equality.
      if (assignment && bindings[id.value] && bindings[id.value] == bindings[assignment->value.value]) {
        if (replacements.empty()) replacements.resize(tree_.expressions.size());
        replacements[id.value] = assignment->value;
      }
    }
    return replacements;
  }
  void ApplyStoredResultElisions(std::span<const std::optional<ExprId>> replacements) {
    // A proposed outer elision uses the RHS normal-result identity, which is
    // preserved by every inner elision. Thus the batch does not depend on
    // proposal application order; no newly rewritten syntax is re-matched.
    for (std::size_t i = 0; i < replacements.size(); ++i) {
      if (replacements[i]) {
        Edit<RecoveryField::kReplacements>(ExprId{static_cast<std::uint32_t>(i)},replacements[i]);
      }
    }
  }
  bool LegacyConfined(const BindingUses& use, std::optional<StmtId> owner) const {
    if (use.outside_body || !owner || !use.first_container) return false;
    const auto range = containers_[owner->value];
    return *use.first_container >= range.begin && *use.last_container < range.end;
  }
  std::optional<StmtId> ReferenceOwner(const FlowReference& reference) const {
    return reference.owner?statement_owners_[reference.owner->value]:std::nullopt;
  }
  std::span<const BindingExtent> RetainedExtents() const {
    const auto& flow = CurrentFlow();
    auto& index = CurrentFacts().extents;
    if (index) return *index;
    std::vector<BindingExtent> extents(uses_.size());
    // Signature observations are not modeled by body flow. Keep that explicit
    // gap; absence from the graph is never proof that a signature use vanished.
    for(std::size_t i=0;i<uses_.size();++i) {
      extents[i].outside=uses_[i].outside_body;
    }
    // Current owners travel with references through replacements and snapshot
    // motion. Source grammar maps those statement owners to lexical destinations.
    // Inspect all retained references, including unreachable printed syntax:
    // control reachability does not excuse a dangling lexical name.
    for(const auto& reference:flow.references) {
      auto& extent=extents[reference.binding.value];
      // Count writes even if no lexical owner is known. A projected
      // undefined store is still a write for copy propagation.
      if (reference.kind == FlowReferenceKind::kWrite) ++extent.writes;
      const auto owner=ReferenceOwner(reference);
      if(!owner){extent.outside=true;continue;}
      const auto position=containers_[owner->value].begin;
      extent.first=extent.first?std::min(*extent.first,position):position;
      extent.last = std::max(extent.last, position);
    }
    return index.emplace(std::move(extents));
  }
  bool Confined(const BindingExtent& extent,std::optional<StmtId> owner) const {
    if(extent.outside || !owner || !extent.first)return false;
    const auto range=containers_[owner->value];
    return *extent.first>=range.begin && extent.last<range.end;
  }
  struct CoveredWrite {
    std::optional<ExprId> expression;
    ExprId value;
    std::optional<StmtId> declaration;
    FlowDefinitionKind kind;
    FlowWriteEffect effect;
    std::optional<StmtId> statement;
    std::optional<StmtId> initialization;
  };
  void RemoveCoveredWrite(const CoveredWrite& selected,StmtId placeholder) {

    if(selected.expression) {
      Edit<RecoveryField::kReplacements>(*selected.expression,selected.value);
      DiscardDeclaration(placeholder);
    } else {
      RequireTree(selected.declaration.has_value(),TreeStructureError::kOwnership);
      Edit<RecoveryField::kDeclarationValues>(*selected.declaration,DeclarationValue{selected.value,{}});
      if(placeholder!=*selected.declaration)DiscardDeclaration(placeholder);
    }
    // Value propagation retires the current binding completion independently
    // of the selected value producer and its original empty placeholder.
    if(selected.initialization && *selected.initialization!=placeholder &&
        plan_.declaration_completions[selected.initialization->value])DiscardDeclaration(*selected.initialization);
  }
  struct BindingReadCoverage {
    explicit BindingReadCoverage(PhaseArena& memory)
        : declarations(&memory), covered_writes(&memory) {}
    std::pmr::vector<std::optional<StmtId>> declarations;
    std::pmr::vector<std::optional<CoveredWrite>> covered_writes;
  };
  BindingReadCoverage AnalyzeBindingReadCoverage(const RecoveryFlow& flow,
      const ExpressionFacts& expressions, const FlowReadCoverage& coverage, PhaseArena& memory) const {
    BindingReadCoverage result(memory);
    result.declarations.resize(uses_.size());
    result.covered_writes.resize(uses_.size());
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      const auto& definition=flow.definitions[i];
      if(coverage.definitions[i] && definition.value && (definition.write || definition.declaration) &&
          (definition.kind==FlowDefinitionKind::kAssignment||definition.kind==FlowDefinitionKind::kInitializer)) {
        CoveredWrite selected{definition.write,*definition.value,definition.declaration,definition.kind,definition.effect,{},
            flow.bindings[definition.binding.value].declaration};
        if(!definition.write)selected.statement=definition.declaration;
        // Ownership identifies what a whole-statement deletion would remove.
        // Other occurrences still support write-to-RHS projection; this is not
        // an admission condition on their control-flow layout.
        const auto discarded=flow.events[definition.point.value].discarded;
        if(discarded && definition.write) {
          const auto statement=flow.discarded[discarded->value].statement;
          const auto* effect=std::get_if<ExpressionStmt>(&tree_.statements[statement.value].statement);
          if(effect && expressions.roots[effect->expression.value]==*definition.write)selected.statement=statement;
        }
        result.covered_writes[definition.binding.value]=selected;
      }
      // Keep the retained initialization identity supplied by this projection.
      // Original traversal order is not evidence that a declaration still
      // exists, initializes this storage, or covers its current reads.
      if(coverage.definitions[i] && definition.declaration &&
          (definition.kind==FlowDefinitionKind::kInitializer || definition.kind==FlowDefinitionKind::kUndefined))
        result.declarations[definition.binding.value]=definition.declaration;
    }
    return result;
  }
  const FlowConstants& CurrentConstants() const {
    return CurrentAnalyses(RecoveryFact::kConstants).Constants();
  }
  const FlowCopies& CurrentCopies() const {
    return CurrentAnalyses(RecoveryFact::kCopies).Copies();
  }
  bool HasPrivateReads() const {
    return CurrentAnalyses(RecoveryFact::kFlow).HasPrivateReads();
  }
  void Constants() {
    bool candidate=false;
    for(const auto& use:uses_){candidate|=use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped;}
    if(!candidate||!HasPrivateReads())return;
    const auto& values=CurrentConstants();
    PhaseArena pass_rows;
    std::pmr::vector<std::optional<PrimitiveId>> proposed{&pass_rows};proposed.resize(uses_.size());
    for(std::size_t i=0;i<uses_.size();++i) {
      const auto& use=uses_[i];
      if(use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&values.values[i])proposed[i]=values.values[i]->literal;
    }
    std::pmr::vector<FlowReadConstant> read_proposals{&pass_rows};read_proposals.resize(values.reads.size());std::size_t read_count=0;
    for(const auto& read:values.reads) {
      const auto* source=std::get_if<FlowBindingValue>(&value_equations_[read.expression.value]);
      RequireTree(source!=nullptr,TreeStructureError::kOwnership);const auto& use=uses_[source->binding.value];
      if(use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&
          (!plan_.read_literals[read.expression.value]||!SameLiteral(*plan_.read_literals[read.expression.value],read.primitive)))
        read_proposals[read_count++]=read;
    }
    // Read substitution only. DeadDefinitions/InitialValues/Bindings decide
    // writes, required evaluations and lexical completion on fresh facts.
    for(std::size_t i=0;i<proposed.size();++i) {
      if(!proposed[i]||(plan_.literals[i]&&SameLiteral(*plan_.literals[i],*proposed[i])))continue;
      Edit<RecoveryField::kLiterals>(SymbolId{static_cast<std::uint32_t>(i)},proposed[i]);
    }
    for(std::size_t i=0;i<read_count;++i){const auto& edit=read_proposals[i];Edit<RecoveryField::kReadLiterals>(edit.expression,edit.primitive);}
  }
  void BindingValues() {
    bool candidate=false;
    for(const auto& use:uses_){candidate|=use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&!use.outside_body;}
    if(!candidate||!HasPrivateReads())return;
    const auto& values=CurrentConstants();
    const auto& copies=CurrentCopies();
    RequireTree(copies.reads.size()<=std::numeric_limits<std::size_t>::max()-values.binding_reads.size(),TreeStructureError::kResourceLimit);
    PhaseArena pass_rows;
    std::pmr::vector<FlowReadBinding> reads{&pass_rows};reads.reserve(values.binding_reads.size()+copies.reads.size());
    // Both common results are sorted by occurrence. Prefer a proved immutable
    // value when available; current-copy equality never becomes an invariant.
    std::size_t value_at=0,copy_at=0;
    while(value_at<values.binding_reads.size()||copy_at<copies.reads.size()) {
      FlowReadBinding read;
      if(value_at<values.binding_reads.size()&&(copy_at==copies.reads.size()||
          values.binding_reads[value_at].expression.value<=copies.reads[copy_at].expression.value)) {
        read=values.binding_reads[value_at++];
        if(copy_at<copies.reads.size()&&copies.reads[copy_at].expression==read.expression)++copy_at;
      }else {const auto& copy=copies.reads[copy_at++];read={copy.expression,copy.source};}
      const auto* source=std::get_if<FlowBindingValue>(&value_equations_[read.expression.value]);
      RequireTree(source!=nullptr,TreeStructureError::kOwnership);const auto& use=uses_[source->binding.value];
      const auto kind=tree_.symbols[read.binding.value].kind;
      // Copy equality describes values after a successful read. A new
      // enclosing-cell read has no original initialization/completion proof
      // at this occurrence, even when its spelling resolves to the same cell.
      if(kind==BindingKind::kModule||kind==BindingKind::kCapture)continue;
      if(use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&!use.outside_body&&
          !uses_[read.binding.value].generation_storage&&
          plan_.ReadBinding(read.expression,source->binding)!=read.binding)reads.push_back(read);
    }
    if(reads.empty())return;
    const auto& flow=CurrentFlow();
    std::pmr::vector<std::optional<std::size_t>> occurrence{&pass_rows};occurrence.resize(tree_.expressions.size());
    for(std::size_t i=0;i<reads.size();++i){occurrence[reads[i].expression.value]=i;}
    std::pmr::vector<SourceNameQuery> queries{&pass_rows};std::pmr::vector<std::size_t> read_owners{&pass_rows};
    std::pmr::vector<std::uint8_t> read_blocked{&pass_rows};
    queries.reserve(reads.size());read_owners.reserve(reads.size());
    read_blocked.resize(reads.size());
    std::size_t query_count=0;
    for(const auto& reference:flow.references){
      if(reference.kind!=FlowReferenceKind::kRead)continue;
      const auto* expression=std::get_if<ExprId>(&reference.site);
      const auto at=expression&&!occurrence.empty()?occurrence[expression->value]:std::nullopt;
      if(!at)continue;
      const auto target=reads[*at].binding;
      if(!reference.owner||!flow.BindingInScope(target,reference.owner)){read_blocked[*at]=1;continue;}
      queries.push_back({target,reference.owner});read_owners.push_back(*at);++query_count;
    }
    const auto resolved=ResolveNames(flow,queries);
    for(std::size_t i=0;i<query_count;++i){if(resolved[i]!=SourceNameResolution::kResolved)read_blocked[read_owners[i]]=1;}
    // Commit equality at its actual occurrence. A future storage merge may
    // rename a carrier, but cannot silently retarget these proved reads. The
    // shared current/trial model sees their actual names, units and effects.
    // All-write invariants remain analysis facts, not slot-indexed plan edits.
    for(std::size_t i=0;i<reads.size();++i){if(!read_blocked[i]){Edit<RecoveryField::kReadSources>(reads[i].expression,reads[i].binding);}}
  }
  void Aliases() {
    // A single retained definition must cover all source reads, including each
    // copy RHS; each copy definition must in turn cover its destination reads.
    // A source re-execution reaching a destination read without re-executing
    // its copy would also admit a path bypassing that copy from function entry,
    // contradicting coverage. This is the SSA copy-propagation obligation;
    // name resolution, escaping cells and activation remain separate below.
    bool candidate=false;
    for(std::size_t i=0;i<uses_.size();++i) {
      const auto& use=uses_[i];
      if(!use.private_storage || use.RetainsStorage() || !use.declaration || use.escaped || plan_.literals[i])continue;
      candidate=true;
    }
    if(!candidate)return;
    const auto& expressions=AnalyzeExpressions();
    // Every earlier commit invalidates these facts. No-op passes can share
    // immutable flow/liveness; coverage and producer identity use one projection.
    const auto& flow = CurrentFlow();
    const auto& reads = CurrentAnalyses(RecoveryFact::kLiveness).Coverage();
    const auto extents = RetainedExtents();
    PhaseArena memory;
    const auto coverage = AnalyzeBindingReadCoverage(flow, expressions, reads, memory);
    std::pmr::vector<std::optional<SymbolId>> roots(uses_.size(), &memory);
    std::pmr::vector<std::uint8_t> discard_rhs(uses_.size(), &memory);
    std::pmr::vector<std::optional<SymbolId>> heads(uses_.size(), &memory);
    std::pmr::vector<std::optional<SymbolId>> next(uses_.size(), &memory);
    std::pmr::vector<SymbolId> queue(uses_.size(), &memory);
    std::size_t ready = 0;
    // ECMA-262 2024 FunctionDeclarationInstantiation: only a non-strict,
    // non-arrow simple parameter list may couple formals to mapped arguments.
    // Scope activation initializes catch/self and all body-entry parameters;
    // local/module/capture absence of writes is not an initialization proof.
    const auto implicit=[&](BindingKind kind) {
      switch(kind) {
        case BindingKind::kParameter:return !mapped_arguments_;
        case BindingKind::kCatchParameter:case BindingKind::kFunctionSelf:return true;
        case BindingKind::kLocal:case BindingKind::kCompilerTemporary:
        case BindingKind::kCapture:case BindingKind::kModule:return false;
        case BindingKind::kClassInner:
          RequireTree(bool(tree_.class_scope), TreeStructureError::kBinding);
          return true;
        case BindingKind::kCaptureRequirement:
          throw TreeStructureError::kBinding;
      }
      throw TreeStructureError::kBinding;
    };
    for(std::size_t i=0;i<uses_.size();++i) {
      const auto& use=uses_[i];
      const auto symbol=SymbolId{static_cast<std::uint32_t>(i)};
      if(!extents[i].writes&&!use.escaped&&implicit(tree_.symbols[i].kind)) {
        roots[i]=symbol;queue[ready++]=symbol;continue;
      }
      // Declaration completion is another initialization event, not an opcode
      // or producer shape. Retain its original value/effects/NamedEvaluation;
      // only later private copies disappear. The same observation lifetime
      // prevents stale copies across activation/TDZ/catch/loop boundaries.
      if(!extents[i].writes&&!use.escaped&&coverage.declarations[i]&&
          Confined(extents[i],lexical_[coverage.declarations[i]->value])) {
        roots[i]=symbol;queue[ready++]=symbol;continue;
      }
      if(extents[i].writes!=1||use.escaped||!coverage.covered_writes[i]||plan_.literals[i])continue;
      const auto& selected=*coverage.covered_writes[i];
      if(!use.private_storage || use.RetainsStorage() || !use.declaration ||
          (selected.kind==FlowDefinitionKind::kAssignment && selected.effect!=FlowWriteEffect::kInert)) {
        // Keep observable writes and source/cell storage as roots. Coverage
        // permits copying their successful value, not deleting their completion.
        // A deleted constant store cannot provide retained storage.
        roots[i]=symbol;queue[ready++]=symbol;
        continue;
      }
      const auto rhs=selected.value;
      discard_rhs[i]=expressions.evaluations[rhs.value]==ExpressionEvaluation::kInert;
      // Normal-result identity is shared across sequence, choice and assignment
      // composition. Eliminating storage never authorizes dropping RHS effects.
      if(const auto copy=expressions.bindings[rhs.value];copy && !uses_[copy->value].generation_storage) {
        next[i]=heads[copy->value];heads[copy->value]=symbol;
      } else {roots[i]=symbol;queue[ready++]=symbol;}
    }
    std::size_t candidates=0;
    for(std::size_t at=0;at<ready;++at) {
      const auto source=queue[at];
      for(auto target=heads[source.value];target;target=next[target->value]) {
        RequireTree(!roots[target->value]&&ready<queue.size(),TreeStructureError::kOwnership);
        roots[target->value]=roots[source.value];queue[ready++]=*target;++candidates;
      }
    }
    if(!candidates)return;
    std::pmr::vector<std::optional<SymbolId>> copy_targets{&memory};
    std::pmr::vector<SourceRetirement> candidates_mask{&memory};
    std::pmr::vector<SourceRetirementQuery> references{&memory};
    std::pmr::vector<SourceRetentionDemand> scope_demands{&memory};
    copy_targets.resize(tree_.statements.size());candidates_mask.resize(uses_.size());
    references.resize(flow.references.size());scope_demands.resize(flow.references.size());
    for(std::size_t i=0;i<roots.size();++i) {
      if(!roots[i]||roots[i]->value==i)continue;
      candidates_mask[i]=SourceRetirement::kProposed;
      // Only inert statement RHS reads vanish with their destination. An
      // embedded/observable RHS remains independently required after retirement.
      const auto statement=coverage.covered_writes[i]->statement;
      if(statement&&discard_rhs[i])copy_targets[statement->value]=SymbolId{static_cast<std::uint32_t>(i)};
    }
    std::size_t count=0,demand_count=0;
    for(const auto& read:flow.references) {
      if(read.kind!=FlowReferenceKind::kRead)continue;
      if(!roots[read.binding.value]||roots[read.binding.value]==read.binding)continue;
      RequireTree(read.owner.has_value(),TreeStructureError::kOwnership);
      const auto discarded=flow.events[read.point.value].discarded;
      const auto target=discarded?copy_targets[flow.discarded[discarded->value].statement.value]:std::nullopt;
      references[count++]={{*roots[read.binding.value],read.owner},read.binding,target};
      // Lexical containment remains independent of name resolution and TDZ.
      if(!flow.BindingInScope(*roots[read.binding.value],read.owner))scope_demands[demand_count++]={read.binding,target};
    }
    references.resize(count);scope_demands.resize(demand_count);
    auto analyzed=AnalyzeSourceNameRetirement(flow,candidates_mask,references,scope_demands);
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    auto retirement=std::get<SourceNameRetirement>(std::move(analyzed));
    // An owned delta survives invalidation. No shared fact is consulted after
    // BeginCommit; value/effect eligibility and common name closure are complete.
    for(std::size_t i=0;i<roots.size();++i) {
      if(!roots[i]||roots[i]->value==i||retirement.presence[i]==SourceBindingPresence::kRetained)continue;
      const auto& selected=*coverage.covered_writes[i];const auto& use=uses_[i];
      Edit<RecoveryField::kAliases>(SymbolId{static_cast<std::uint32_t>(i)},roots[i]);
      RemoveCoveredWrite(selected,*use.declaration);
      if(const auto& site=declaration_sites_[i])Edit<RecoveryField::kDeclarations>(site->statement,std::nullopt);
      if(selected.statement && discard_rhs[i]) {
        Edit<RecoveryField::kOmissions>(*selected.statement,1);Edit<RecoveryField::kDeclarations>(*selected.statement,std::nullopt);
      }
    }
  }
  void PublishDerivedSuperPrefixes(const RecoveryFlow& flow) {
    if (tree_.callable != CallableKind::kDerivedConstructor) return;
    for (std::uint32_t i = 0; i < tree_.expressions.size(); ++i) {
      if (!std::holds_alternative<SuperCallExpr>(tree_.expressions[i].expression)) continue;
      const ExprId call{i};
      const auto owner = flow.ExpressionOwner(call);
      if (!owner) continue;
      const auto* statement = std::get_if<ExpressionStmt>(&tree_.statements[owner->value].statement);
      if (!statement || statement->expression == call) continue;
      const auto start = flow.statements[owner->value];
      auto point = flow.expressions[i];
      // Ark's TypeScript frontend needs a standalone super call. Hoist only
      // through empty source entry events with the same statement owner.
      // Reads, scope changes, branches and cleanup remain order barriers.
      // The native action binds and returns the same initialized receiver.
      while (point != start) {
        const auto incoming = flow.events[point.value].incoming;
        if (!incoming) break;
        const auto& edge = flow.edges[*incoming];
        const auto& previous = flow.events[edge.from.value];
        if (!edge.active || edge.incoming || edge.outgoing || edge.completion != FlowCompletion::kNormal ||
            previous.owner != *owner || previous.kind != FlowEventKind::kControl ||
            previous.effect != ExpressionEvaluation::kInert) break;
        point = edge.from;
      }
      if (point == start) plan_.derived_super_prefixes.push_back({*owner, call});
    }
    std::ranges::sort(plan_.derived_super_prefixes, {}, &DerivedSuperPrefix::statement);
  }
  void PublishScopeUses(const RecoveryFlow& flow) {
    plan_.scope_uses.resize(tree_.symbols.size());
    if (has_array_steps_) {
      for (std::size_t i = 0; i < flow.bindings.size(); ++i)
        plan_.scope_uses[i].stable_entry = flow.bindings[i].stable_entry;
    } else if (!tree_.labels.empty()) {
      // DirectLocalCompletion also consumes entry identity. A labelled method
      // need not contain an array pattern. Only parameters are eligible.
      for (const auto& parameter : tree_.parameters) {
        const auto i = parameter.symbol.value;
        plan_.scope_uses[i].stable_entry = flow.bindings[i].stable_entry;
      }
    }
    // Reuse the full StatementChild preorder recorded by PrepareBindingScopes.
    // Projections can omit events, but cannot renumber syntax owners.
    const auto& order = statement_order_;
    for(const auto& definition:flow.definitions) {
      const auto binding=definition.binding;
      if(flow.bindings[binding.value].exposure!=FlowBindingExposure::kPrivate)continue;
      auto& use=plan_.scope_uses[binding.value];
      use.private_temporary=tree_.symbols[binding.value].kind==BindingKind::kCompilerTemporary;
      if(definition.kind!=FlowDefinitionKind::kUndefined||!definition.declaration)continue;
      const auto* declaration=std::get_if<DeclarationStmt>(&tree_.statements[definition.declaration->value].statement);
      if(!declaration||declaration->initializer)continue;
      if(use.declaration)use.unlocated=true;
      else use.declaration=definition.declaration;
    }
    const auto observe = [&](BindingScopeUse& use, std::optional<StmtId> owner) {
      if (!owner) { use.unlocated = true; return; }
      const auto position = order[owner->value];
      if (!use.first || position < order[use.first->value]) use.first = owner;
      if (!use.last || position > order[use.last->value]) use.last = owner;
    };
    // A private completion selector needs the same saturated reference
    // proof as a defaulted array binding. Count in the existing flow walk.
    const bool count_references = has_array_steps_ || !tree_.labels.empty();
    for (const auto& reference : flow.references) {
      auto& use = plan_.scope_uses[reference.binding.value];
      use.closed_storage = cells_.access[reference.binding.value] == CellVisibility::kClosed;
      if (reference.kind == FlowReferenceKind::kWrite && use.declaration &&
          reference.site == FlowReferenceSite{*use.declaration}) continue;
      if (count_references && use.private_temporary && use.references < BindingScopeUse::kReferenceSaturation)
        ++use.references;
      if (reference.kind == FlowReferenceKind::kWrite) {
        using Writes = BindingScopeUse::Writes;
        use.writes = use.writes == Writes::kNone ? Writes::kOne : Writes::kMultiple;
      }
      const auto prior = use.first;
      observe(use, reference.owner);
      if (prior != use.first) {
        use.read_at_first = false;
        use.declaration_before_first = use.declaration && order[use.declaration->value] < order[use.first->value];
      }
      if (reference.owner == use.first && reference.kind == FlowReferenceKind::kRead)
        use.read_at_first = true;
    }
    plan_.capture_uses_complete = cells_.captures_complete;
    plan_.rest_capture_uses_complete = !rest_record_reads_.empty() && plan_.capture_uses_complete;
    if (tree_.script_scope || !cells_.captures.empty()) {
      // A caller can observe a cell as soon as its closure is created.
      for (const auto& capture : cells_.captures) {
        const auto binding = plan_.Storage(capture.binding);
        auto& use = plan_.scope_uses[binding.value];
        const auto owner = flow.ExpressionOwner(capture.creation);
        if (!owner || !use.first || order[owner->value] <= order[use.first->value])
          use.capture_at_or_before_first_use = true;
        if (tree_.script_scope && tree_.symbols[binding.value].scope == tree_.body_scope)
          observe(use, owner);
      }
      if (tree_.script_scope && !cells_.captures_complete) for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
        if (tree_.symbols[i].scope == tree_.body_scope) plan_.scope_uses[i].unlocated = true;
      }
    }
    // Only statement projections that coalesce writes need a storage proof.
    // The flow has already verified removal of the original declaration and
    // its uses. Snapshot transports to a different live binding keep it live.
    for (const auto assignment : nullish_.statement_assignments) {
      if (!assignment) continue;
      const auto& store = std::get<AssignmentExpr>(tree_.expressions[assignment->value].expression);
      const auto binding = std::get<SymbolTarget>(store.target).symbol;
      auto& use = plan_.scope_uses[binding.value];
      const auto declaration = uses_[binding.value].declaration;
      use.retired = declaration && plan_.omitted[declaration->value] && !uses_[binding.value].escaped &&
          tree_.symbols[binding.value].kind == BindingKind::kCompilerTemporary &&
          plan_.Storage(binding) == binding && !use.private_temporary && !use.first && !use.unlocated;
    }
  }
  void RetireFieldGuardStorage(const RecoveryFlow& flow) {
    if (!has_field_definitions_ || nullish_.projections.empty()) return;
    struct Save {
      ExprId guard, store, value;
      StmtId field, declaration;
      bool retained = false;
    };
    PhaseArena save_rows;
    std::pmr::vector<std::optional<Save>> saves{&save_rows};
    for (std::size_t i = 0; i < nullish_.projections.size(); ++i) {
      if (!nullish_.projections[i]) continue;
      const ExprId guard{static_cast<std::uint32_t>(i)};
      const auto store = nullish_.Base(tree_, guard);
      if (!plan_.normal_stores[store.value] || nullish_.Omission(guard) || nullish_.Omission(store)) continue;
      const auto owner = flow.ExpressionOwner(guard);
      if (!owner || owner != flow.ExpressionOwner(store)) continue;
      const auto* statement = std::get_if<ExpressionStmt>(&tree_.statements[owner->value].statement);
      if (!statement || !std::holds_alternative<FieldDefinitionExpr>(tree_.expressions[statement->expression.value].expression)) continue;
      const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[store.value].expression);
      const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
      if (!target || plan_.Storage(target->symbol) != target->symbol) continue;
      const auto binding = target->symbol.value;
      const auto& scope = plan_.scope_uses[binding];
      const auto& use = uses_[binding];
      if (!scope.private_temporary || !scope.declaration || scope.unlocated ||
          use.escaped || use.outside_body || use.named_creation || use.RetainsStorage()) continue;
      if (saves.empty()) saves.resize(tree_.symbols.size());
      auto& save = saves[binding];
      if (save) save->retained = true;
      else save = Save{guard, store, assignment->value, *owner, *scope.declaration};
    }
    if (saves.empty()) return;
    // The flow deliberately keeps the original null/undefined control and
    // its reads. Only the selected guard may remove those name observations.
    // The completed RHS stays at its original occurrence and lexical scope.
    for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
      const SymbolId binding{static_cast<std::uint32_t>(i)};
      const auto storage = plan_.Storage(binding);
      if (storage != binding && saves[storage.value]) saves[storage.value]->retained = true;
    }
    for (const auto& reference : flow.references) {
      auto& save = saves[reference.binding.value];
      if (!save || save->retained) continue;
      if (reference.kind == FlowReferenceKind::kWrite) {
        save->retained = reference.site != FlowReferenceSite{save->store} &&
            reference.site != FlowReferenceSite{save->declaration};
      } else {
        const auto* read = std::get_if<ExprId>(&reference.site);
        save->retained = !read || reference.owner != save->field ||
            nullish_.Omission(*read) != NullishRoot{save->guard};
      }
    }
    // Also check the canonical occurrences. The printer selects nullish
    // syntax before binding replacements, so a read removed by a different
    // flow edit cannot by itself justify removing a declaration here.
    for (const auto expression : std::span(completions_).first(completion_count_)) {
      const auto& node = tree_.expressions[expression.value].expression;
      if (const auto* read = std::get_if<SymbolExpr>(&node)) {
        const auto binding = plan_.Storage(plan_.ReadBinding(expression, read->symbol));
        auto& save = saves[binding.value];
        if (save && nullish_.Omission(expression) != NullishRoot{save->guard}) save->retained = true;
      } else if (const auto* assignment = std::get_if<AssignmentExpr>(&node)) {
        if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) {
          auto& save = saves[plan_.Storage(target->symbol).value];
          if (save && save->store != expression) save->retained = true;
        }
      }
    }
    for (std::size_t i = 0; i < saves.size(); ++i) {
      const auto& save = saves[i];
      if (!save || save->retained) continue;
      plan_.replacements[save->store.value] = save->value;
      plan_.normal_stores[save->store.value] = 0;
      plan_.evaluations[save->store.value] = plan_.evaluations[save->value.value];
      plan_.omitted[save->declaration.value] = 1;
      plan_.scope_uses[i] = {};
    }
  }
  BindingInitializers Finish() {
    // Scope and TDZ facts belong to the committed projection. Speculative
    // snapshot moves can cross a reference during analysis; output can only
    // use a super RHS whose effective evaluation is inert at that occurrence.
    if (tree_.home_object != HomeObjectBinding::kNone) {
      for (std::uint32_t i = 0; i < tree_.expressions.size(); ++i) {
        const auto* store = std::get_if<AssignmentExpr>(&tree_.expressions[i].expression);
        if (!store || store->lookup != analysis::PropertyLookup::kSuper) continue;
        const auto rhs = store->value.value;
        if (tree_.callable == CallableKind::kDerivedConstructor &&
            std::holds_alternative<ThisExpr>(tree_.expressions[rhs].expression)) {
          RequireTree(original_ && ProjectedSuperThisStore(tree_, ExprId{i}, *original_, plan_),
              TreeStructureError::kOwnership);
        } else {
          RequireTree(plan_.evaluations[rhs] == ExpressionEvaluation::kInert, TreeStructureError::kOwnership);
        }
      }
    }
    for (std::size_t i = 0; i < tree_.children.size(); ++i) {
      plan_.child_counts[i + 1] = plan_.child_counts[i] + !plan_.omitted[tree_.children[i].value];
    }
    cost_.witnesses=progress_?progress_->Witnesses():0;plan_.cost=cost_;
    if (method_) {
      if (facts_ && facts_->projection) {
        facts_->analyses.reset();
        kind_scratch_.Retire(*facts_->projection);
      }
      kind_scratch_.traversal = std::move(method_->candidate.traversal);
      kind_scratch_.Release(WorkerContext::Current().RecoveryRows());
    }
    return std::move(plan_);
  }
  void ObserveContainer(BindingUses& use, std::optional<StmtId> container) {
    if (container) {
      const auto at = containers_[container->value].begin;
      use.first_container = use.first_container ? std::min(*use.first_container, at) : at;
      use.last_container = use.last_container ? std::max(*use.last_container, at) : at;
    } else use.outside_body = true;
  }
  void Observe(SymbolId symbol, ExprId expression, std::optional<StmtId> container,
      std::optional<StmtId> projector) {
    auto& use = uses_[symbol.value]; if (!use.first) use.first = expression;
    if (projector) {
      RequireTree(projection_count_ < projection_observations_.size(), TreeStructureError::kOwnership);
      projection_observations_[projection_count_++] = {symbol, *projector};
    }
    else ObserveContainer(use, container);
  }
  void Capture(SymbolId symbol, ExprId occurrence, std::optional<StmtId> container,
      std::optional<StmtId> projector) {
    // Creation is the earliest possible observation through this live cell.
    // Never infer read-only from the parent's lack of writes; child calls may
    // mutate it. Counting creation before RHS completion protects TDZ/throws.
    Observe(symbol, occurrence, container, projector);
  }
  void Scan(ExprId root, std::optional<StmtId> container, std::optional<StmtId> projector) {
    std::size_t pending = 1; expressions_[0] = {root};
    while (pending) {
      const auto visit = expressions_[--pending];
      const auto& node = tree_.expressions[visit.expression.value].expression;
      if (!visit.finish) {
        expression_owners_[visit.expression.value]=projector?projector:container;
        expression_projections_[visit.expression.value]=projector.has_value();
        expressions_[pending++] = {visit.expression, true, visit.field_receiver};
        const auto first_child=pending;
        const auto* field = std::get_if<FieldDefinitionExpr>(&node);
        has_field_definitions_ |= field != nullptr;
        VisitExpressionChildren(tree_, node, [&](ExprId child) {
          RequireTree(pending < expressions_.size(), TreeStructureError::kOwnership);
          expressions_[pending++] = {child, false, visit.field_receiver || (field && child == field->receiver)};
        });
        // VisitExpressionChildren owns source evaluation order. A LIFO worklist
        // must reverse its pushed children, never evaluate arguments backwards.
        // Shared flow owns branch/activation and initialization facts. Here
        // RHS completion still precedes the original identifier PutValue.
        std::reverse(expressions_.begin()+first_child,expressions_.begin()+pending);
        if (const auto* read = std::get_if<SymbolExpr>(&node)) Observe(read->symbol, visit.expression, container, projector);
        for(const auto& capture:cells_.Captured(visit.expression))
          Capture(capture.binding,visit.expression,container,projector);
        if (const auto* update = std::get_if<UpdateExpr>(&node)) {
          Observe(update->symbol, visit.expression, container, projector);
        }
      } else {
        RequireTree(completion_count_ < completions_.size(), TreeStructureError::kOwnership);
        completions_[completion_count_++] = visit.expression;
        if (const auto* assignment = std::get_if<AssignmentExpr>(&node)) {
          if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) {
            Observe(target->symbol, visit.expression, container, projector);
            auto& use=uses_[target->symbol.value];
            use.field_receiver_write |= visit.field_receiver;
            const auto& rhs = tree_.expressions[assignment->value.value].expression;
            use.named_creation |= std::holds_alternative<FunctionExpr>(rhs) || std::holds_alternative<ClassExpr>(rhs);
          }
        }
      }
    }
  }
  void Enter(const StatementVisit& visit) {
    const auto& node = tree_.statements[visit.statement.value].statement;
    std::visit([&](const auto& syntax) {
      using T = std::decay_t<decltype(syntax)>;
      if constexpr (std::is_same_v<T, DeclarationStmt>) {
        if (syntax.initializer) Scan(*syntax.initializer, visit.lexical, visit.projector);
        const auto& symbol = tree_.symbols[syntax.symbol.value]; auto& use = uses_[syntax.symbol.value];
        if ((symbol.kind == BindingKind::kCompilerTemporary || symbol.kind == BindingKind::kLocal) &&
            (symbol.declaration == DeclarationKind::kLet || symbol.declaration == DeclarationKind::kConst) && visit.container && !visit.projected) {
          use.declaration = visit.statement;
          use.private_storage = symbol.kind == BindingKind::kCompilerTemporary;
          if(syntax.initializer) {
            const auto& rhs=tree_.expressions[syntax.initializer->value].expression;
            use.named_creation |= std::holds_alternative<FunctionExpr>(rhs)||std::holds_alternative<ClassExpr>(rhs);
          }
        }
      } else if constexpr (std::is_same_v<T, ExpressionStmt>) {
        Scan(syntax.expression, visit.lexical, visit.projector);
        const auto entry=loops_.initializer_owners[visit.statement.value];
        if((!visit.projected && visit.container) || entry)
          declaration_containers_[visit.statement.value]=entry?entry:visit.container;
        if (const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[syntax.expression.value].expression))
          if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) {
            auto& use = uses_[target->symbol.value];
            if(use.declaration && declaration_containers_[visit.statement.value] && !use.legacy_initializer)
              use.legacy_initializer=visit.statement;
          }
      } else if constexpr (std::is_same_v<T, ForOfStmt>) {
        Scan(syntax.iterable, visit.lexical, visit.projector);
        uses_[syntax.target.value].outside_body = true;
      } else if constexpr (std::is_same_v<T, ForInStmt>) {
        Scan(syntax.object, visit.lexical, visit.projector);
        // The header owns a write even when the body never reads the key.
        // Keep its existing declaration until native binding projection has
        // separately proved scope, zero-iteration state and activation.
        uses_[syntax.key.value].outside_body = true;
      } else if constexpr (std::is_same_v<T, SwitchCaseStmt>) {
        for (const auto expression : {syntax.condition, syntax.matched, syntax.missed})
          if (expression) Scan(*expression, visit.lexical, visit.projector);
      }
      else if constexpr (std::is_same_v<T, IfStmt>) Scan(syntax.condition, visit.lexical, visit.projector);
      else if constexpr (std::is_same_v<T, ReturnStmt>) { if (syntax.value) Scan(*syntax.value, visit.lexical, visit.projector); }
      else if constexpr (std::is_same_v<T, ThrowStmt>) Scan(syntax.value, visit.lexical, visit.projector);
      else static_assert(std::is_same_v<T, BlockStmt> || std::is_same_v<T, TryStmt> || std::is_same_v<T, LoopStmt> || std::is_same_v<T, SwitchStmt> ||
          std::is_same_v<T, BreakStmt> || std::is_same_v<T, ContinueStmt> || std::is_same_v<T, DebuggerStmt> || std::is_same_v<T, UnrecoveredStmt>);
    }, node);

  }
  mutable FlowKindScratch kind_scratch_;
  const FunctionTree& tree_;
  const LoopSyntax& loops_;
  const NullishSyntax& nullish_;
  const OriginalFlow* original_;
  const GeneratorInvocationSyntax* invocation_;
  BindingInitializers plan_;
  // Method-local census rows have a single fixed extent. The planner owns
  // the arena before these arrays and outlives every borrowed projection.
  // Published plan vectors retain independent storage.
  std::pmr::vector<BindingUses> uses_{&kind_scratch_.arena};
  std::pmr::vector<std::optional<StmtId>> original_declarations_{&kind_scratch_.arena};
  std::pmr::vector<std::optional<DeclarationSite>> declaration_sites_{&kind_scratch_.arena};
  std::pmr::vector<std::optional<StmtId>> declaration_containers_{&kind_scratch_.arena};
  std::pmr::vector<std::uint8_t> projected_{&kind_scratch_.arena};
  std::pmr::vector<ContainerRange> containers_{&kind_scratch_.arena};
  std::pmr::vector<std::optional<StmtId>> container_parents_{&kind_scratch_.arena};
  std::pmr::vector<std::uint32_t> statement_order_{&kind_scratch_.arena};
  std::pmr::vector<StmtId> container_order_{&kind_scratch_.arena};
  std::pmr::vector<std::optional<StmtId>> lexical_{&kind_scratch_.arena}, projectors_{&kind_scratch_.arena};
  std::pmr::vector<std::optional<StmtId>> retained_bodies_{&kind_scratch_.arena};
  std::pmr::vector<ProjectionObservation> projection_observations_{&kind_scratch_.arena};
  std::size_t projection_count_ = 0;
  std::size_t next_container_ = 0;
  std::pmr::vector<ExpressionVisit> expressions_{&kind_scratch_.arena};
  std::pmr::vector<ExprId> completions_{&kind_scratch_.arena};
  std::size_t completion_count_ = 0;
  std::pmr::vector<std::optional<StmtId>> statement_owners_{&kind_scratch_.arena};
  std::shared_ptr<const SourceScopeLayout> source_layout_;
  std::pmr::vector<SourceBindingShadow> source_shadows_{&kind_scratch_.arena};
  std::vector<std::uint8_t> unique_spellings_;
  std::pmr::vector<std::optional<SourceRegionId>> source_scope_regions_{&kind_scratch_.arena};
  std::pmr::vector<SourceAllocation> source_allocations_{&kind_scratch_.arena};
  std::pmr::vector<LoopEntryOccurrence> loop_entry_occurrences_{&kind_scratch_.arena};
  std::pmr::vector<ScopeId> canonical_scopes_{&kind_scratch_.arena};
  std::pmr::vector<TextId> literal_texts_{&kind_scratch_.arena};
  PrimitiveId undefined_value_;
  std::pmr::vector<FlowValueEquation> value_equations_{&kind_scratch_.arena};
  std::pmr::vector<ExprId> operand_sites_{&kind_scratch_.arena};
  std::pmr::vector<ExprId> rest_record_reads_{&kind_scratch_.arena};
  SourceCells cells_;
  mutable std::optional<analysis::MethodAnalysisContext::Recovery> method_;
  std::pmr::vector<SourceBindingScope> original_binding_scopes_{&kind_scratch_.arena};
  mutable std::pmr::vector<SourceBindingScope> projected_scopes_{&kind_scratch_.arena};
  std::pmr::vector<std::uint8_t> private_bindings_{&kind_scratch_.arena};
  bool has_private_bindings_ = false;
  bool has_field_definitions_ = false;
  bool has_array_steps_ = false;
  std::pmr::vector<std::uint8_t> stable_entries_{&kind_scratch_.arena};
  bool mapped_arguments_=false;
  std::pmr::vector<std::optional<StmtId>> expression_owners_{&kind_scratch_.arena};
  std::pmr::vector<std::uint8_t> expression_projections_{&kind_scratch_.arena};
  std::pmr::vector<StatementVisit> statements_{&kind_scratch_.arena};
  mutable std::optional<BindingPreferences> original_preferences_;
  std::optional<RecoveryWorklist> worklist_;
  std::optional<RecoveryProgress> progress_;
  mutable RecoveryCost cost_;
  std::optional<RecoveryProjection> committed_projection_;
  std::optional<std::vector<BindingElision>> retirement_;
  RecoverySchedule schedule_;
  RecoveryChanges changes_;
  mutable std::optional<ProjectionFacts> facts_;
};
}
std::variant<BindingInitializers, TreeStructureError> PlanBindingInitializers(
    const FunctionTree& tree, const LoopSyntax& loops, const NullishSyntax& nullish, const OriginalFlow* original, const GeneratorInvocationSyntax* invocation) {
  try {
    return Initializers(tree, loops, nullish, original, invocation).Run();
  } catch (TreeStructureError error) { return error;
  } catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit;
  } catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
}
