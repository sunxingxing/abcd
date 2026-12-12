// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "binding_normalization.h"
#include "binding_storage.h"
#include "recovery_changes.h"
#include "source_names.h"
#include "source_name_retirement.h"
#include "binding_initializer.h"
#include "close_frame_selection.h"
#include "generator_invocation_syntax.h"
#include "declaration_retirement.h"
#include "snapshot_projection.h"
#include "original_flow.h"
#include "lexical_super.h"
#include "expression_observation.h"
#include "recovery_schedule.h"
#include "recovery_worklist.h"
#include "recovery_progress.h"
#include "recovery_projection.h"
#include "binding_interference.h"
#include "storage_coalescing.h"
#include "definition_elision.h"
#include "flow_dominance.h"
#include "flow_definitions.h"
#include "flow_constants.h"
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
      TreeCheckBudget& budget, const OriginalFlow* original, const GeneratorInvocationSyntax* invocation)
      : tree_(tree), loops_(loops), nullish_(nullish), budget_(budget), original_(original), invocation_(invocation) {
    if(original_)CheckOriginalFlow(tree_,*original_);
    cells_=AnalyzeSourceCells(tree_,budget_);
    budget.Array(plan_.statements, tree.statements.size()); budget.Array(plan_.omitted, tree.statements.size());
    budget.Array(plan_.statement_values,tree.statements.size());
    budget.Array(plan_.loop_declarations, tree.statements.size());
    budget.Array(plan_.forwarded_values, tree.statements.size());
    budget.Array(plan_.literals, tree.symbols.size());
    budget.Array(plan_.read_literals, tree.expressions.size());
    budget.Array(plan_.read_bindings,tree.symbols.size());
    budget.Array(plan_.read_sources,tree.expressions.size());
    budget.Array(plan_.aliases, tree.symbols.size());
    budget.Array(plan_.storage, tree.symbols.size());
    budget.Array(plan_.undefined_stores, tree.statements.size());
    budget.Array(plan_.declaration_values, tree.statements.size());
    budget.Array(plan_.declaration_completions, tree.statements.size());
    budget.Array(plan_.replacements, tree.expressions.size());
    budget.Array(plan_.transports, tree.expressions.size());
    budget.Array(completions_, tree.expressions.size());
    budget.Array(plan_.entry_counts, loops.initializer_roots.size() + 1);
    budget.Array(plan_.child_counts, tree.children.size() + 1);
    budget.Array(container_parents_, tree.statements.size());
    budget.Array(container_order_, tree.statements.size());
    budget.Array(constant_heads_, tree.symbols.size());budget.Array(constant_next_, tree.symbols.size());
    budget.Array(constant_queue_, tree.symbols.size());
    budget.Array(uses_, tree.symbols.size()); budget.Array(projected_, tree.statements.size());
    budget.Array(original_declarations_,tree.symbols.size());
    budget.Array(declaration_sites_,tree.symbols.size());
    budget.Array(declaration_containers_,tree.statements.size());
    budget.Array(containers_, tree.statements.size());
    budget.Array(lexical_, tree.statements.size()); budget.Array(projectors_, tree.statements.size());
    budget.Array(retained_bodies_, tree.statements.size());
    budget.Array(projection_observations_, ProjectionCapacity());
    budget.Array(expressions_, tree.expressions.size()); budget.Array(statements_, tree.statements.size());
    budget.Array(statement_owners_,tree.statements.size());
    budget.Array(source_scope_regions_,tree.scopes.size());
    budget.Array(source_allocations_,tree.statements.size());
    budget.Array(loop_entry_occurrences_,tree.statements.size());
    budget.Array(canonical_scopes_,tree.statements.size());
    budget.Array(expression_owners_,tree.expressions.size());budget.Array(expression_projections_,tree.expressions.size());
    // A projected result now covers all arms. Moving just the taken arm's
    // original RHS to a copy or return would detach the call from its guard.
    for (std::size_t i = 0; i < nullish_.statement_assignments.size(); ++i) {
      budget.Step();
      const auto assignment = nullish_.statement_assignments[i];
      if (!assignment || (!nullish_.statement_transfers[i] &&
          (nullish_.statement_tail_effects.empty() || !nullish_.statement_tail_effects[i]))) continue;
      const auto& store = std::get<AssignmentExpr>(tree.expressions[assignment->value].expression);
      uses_[std::get<SymbolTarget>(store.target).symbol.value].required_snapshot = true;
    }
    // Shared exception stages are physical prefix writes. Eliminating their
    // storage would require the deferred catch-entry/bypass certificate; do
    // not let ordinary copy/slot cleanup silently invent that projection.
    const auto require_snapshot = [&](ExprId assignment) {
      budget.Step(); const auto* definition = original_->definitions.Find(assignment);
      RequireTree(definition != nullptr, TreeStructureError::kOwnership);
      uses_[definition->binding.value].required_snapshot = true;
    };
    if (original_) {
      // The generation proof owns both the installed cell and its private
      // pending slot. Ordinary declaration, copy, and storage proofs work
      // on values; they cannot move or share either slot's lexical unit.
      for (const auto& slot : original_->carried_slots) {
        budget.Step();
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
            budget.Step();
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
        budget.Step();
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
      budget_.Array(plan_.evaluations,tree_.expressions.size());
      budget_.Array(plan_.normal_stores,tree_.expressions.size());
      return Finish();
    }
    IndexLiteralTexts();
    IndexPrimitiveValues();
    IndexValueEquations();
    for(std::size_t i=0;i<uses_.size();++i){budget_.Step();uses_[i].escaped=cells_.access[i]!=CellVisibility::kClosed;}
    for (const auto& alias : tree_.modules) {
      budget_.Step(); uses_[alias.symbol.value].module_alias = true;
    }
    for (const auto& parameter : tree_.parameters) {
      budget_.Step(); if (parameter.initializer) Scan(*parameter.initializer, {}, {});
    }
    // Expression programs cannot host statement declarations. Loop entry may
    // instead use ForDeclaration after the common completion/scope proof.
    // A loop expression owns a nested nullish statement's destination scope;
    // retain that outer owner regardless of statement arena numbering.
    for (std::size_t i = 0; i < tree_.statements.size(); ++i) {
      budget_.Step();
      if (loops_.initializer_owners[i]) { projected_[i] = 1; projectors_[i] = loops_.initializer_owners[i]; }
      if (!nullish_.statement_omitted_by.empty() && nullish_.statement_omitted_by[i]) {
        projected_[i] = 1; if (!projectors_[i]) projectors_[i] = nullish_.statement_omitted_by[i];
      }
      if (!nullish_.statement_projections.empty() && nullish_.statement_projections[i]) {
        projected_[i] = 1; if (!projectors_[i]) projectors_[i] = StmtId{static_cast<std::uint32_t>(i)};
      }
      if (const auto* loop = std::get_if<LoopStmt>(&tree_.statements[i].statement)) {
        if (const auto& condition = loops_.conditions[i]) {
          if (condition->body) retained_bodies_[condition->body->value] = StmtId{static_cast<std::uint32_t>(i)};
          const auto& block = std::get<BlockStmt>(tree_.statements[loop->body.value].statement);
          for (unsigned child = 0; child < condition->header_count; ++child) {
            budget_.Step(); const auto root = tree_.children[block.first_child + child];
            projected_[root.value] = 1; projectors_[root.value] = StmtId{static_cast<std::uint32_t>(i)};
          }
        }
        if (const auto& transition = loops_.transitions[i]) {
          const auto& block = std::get<BlockStmt>(tree_.statements[transition->block.value].statement);
          for (auto child = transition->first; child < transition->end; ++child) {
            budget_.Step(); const auto root = tree_.children[block.first_child + child];
            projected_[root.value] = 1; projectors_[root.value] = StmtId{static_cast<std::uint32_t>(i)};
          }
        }
      }
      if (const auto first = loops_.tail_starts[i]) {
        const auto& block = std::get<BlockStmt>(tree_.statements[i].statement);
        for (auto child = *first; child < block.child_count; ++child) {
          budget_.Step(); projected_[tree_.children[block.first_child + child].value] = 1;
        }
      }
    }
    std::size_t pending = 1; statements_[0] = {tree_.body};statements_[0].scope=tree_.body_scope;
    while (pending) {
      budget_.Step(); auto& visit = statements_[pending - 1];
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
    for(auto& owner:statement_owners_) {budget_.Step();if(owner)owner=lexical_[owner->value];}
    // Syntax recovery owns source region construction once. Publish current
    // occurrence ownership to the shared flow; consumers never infer lifetime
    // from a declaration's old arena position or perform another scope census.
    budget_.Admit(1, sizeof(SourceScopeLayout) + 2 * sizeof(void*));
    auto source_layout = std::make_shared<SourceScopeLayout>();
    budget_.Array(source_layout->regions, tree_.statements.size());
    budget_.Array(source_layout->occurrences, tree_.statements.size());
    for(std::size_t i=0;i<tree_.statements.size();++i) {
      budget_.Step();source_layout->regions[i]={{containers_[i].begin},{containers_[i].end}};
      if(statement_owners_[i])source_layout->occurrences[i]=SourcePosition{containers_[statement_owners_[i]->value].begin};
      if(loop_entry_occurrences_[i].root)if(const auto region=source_scope_regions_[canonical_scopes_[i].value])
        loop_entry_occurrences_[i].enclosing=SourcePosition{containers_[region->value].begin};
    }
    for(std::size_t i=0;i<uses_.size();++i){budget_.Step();original_declarations_[i]=uses_[i].declaration;}
    for(std::size_t i=0;i<expression_owners_.size();++i) {
      budget_.Step();if(expression_projections_[i]&&expression_owners_[i])expression_owners_[i]=lexical_[expression_owners_[i]->value];
    }
    // Native expression programs execute in their existing projection owner's
    // scope (for headers/updates or optional expressions), not the canonical
    // body block. Resolve after traversal: initializer owners can follow roots.
    // Outermost projection ownership propagates through all descendants.
    for (std::size_t i = 0; i < projection_count_; ++i) {
      budget_.Step(); const auto& observation = projection_observations_[i];
      ObserveContainer(uses_[observation.symbol.value], lexical_[observation.owner.value]);
    }
    // Shared spelling activation publishes nearest-shadow facts once. These
    // canonical names match final reference resolution; projected lifetimes
    // and initialization remain separate current-revision facts.
    auto spelling=AnalyzeTreeSpellings(tree_,budget_);
    unique_spellings_=std::move(spelling.unique);
    source_layout->spellings=std::move(spelling.bindings);
    source_layout->names=std::move(spelling.names);
    source_layout_=std::move(source_layout);
    const auto& shadowed=spelling.shadowed;
    budget_.Array(source_shadows_,shadowed.size());std::size_t shadow_count=0;
    for(std::size_t i=0;i<shadowed.size();++i) {
      budget_.Step();if(shadowed[i])source_shadows_[shadow_count++]={*shadowed[i],source_scope_regions_[tree_.symbols[i].scope.value],SymbolId{static_cast<std::uint32_t>(i)}};
    }
    source_shadows_.resize(shadow_count);
    // Source entry identity is adapted once after capture/signature census.
    // Mapped arguments and unmodeled signature observations cannot ground a
    // stable value. Retained body writes are checked by the common value solver.
    mapped_arguments_=cells_.mapped_arguments;
    budget_.Array(stable_entries_,uses_.size());
    for(std::size_t i=0;i<uses_.size();++i){budget_.Step();const auto kind=tree_.symbols[i].kind;
      stable_entries_[i]=!uses_[i].escaped&&!uses_[i].outside_body&&
          ((kind==BindingKind::kParameter&&!mapped_arguments_)||kind==BindingKind::kFunctionSelf);}
    PrepareBindingScopes();
    TreeCheckBudget fixed_inputs(budget_.Remaining());
    checked_inputs_.emplace(RecoveryFlowInputs::Verify(tree_, original_, fixed_inputs));
    canonical_order_ = CanonicalRecoveryOrder::Verify(tree_,
        std::span<const ExprId>(completions_).first(completion_count_), fixed_inputs);
    budget_.Admit(fixed_inputs.Bytes(), 1);
    budget_.Step(fixed_inputs.Work());
    const auto fixed_bytes = checked_inputs_->LexicalIndexBytes() +
        (canonical_order_ ? canonical_order_->RetainedBytes() : 0);
    budget_.Release(fixed_inputs.Bytes()-fixed_bytes);
    if(original_&&!original_->object_rests.empty()) {
      VerifyObjectRestSurface(tree_,*original_,budget_);
      auto retained=BuildProjectedFlow(plan_,declaration_sites_);
      PublishScopeUses(retained.flow);
      plan_.repeated_pattern_saves=std::move(retained.flow.repeated_pattern_saves);
      plan_.normal_stores=std::move(retained.expressions.normal_stores);
      plan_.evaluations=std::move(retained.expressions.evaluations);
      for(std::size_t i=0;i<loops_.initializer_roots.size();++i){budget_.Step();plan_.entry_counts[i+1]=plan_.entry_counts[i]+!plan_.omitted[loops_.initializer_roots[i].statement.value];}
      return Finish();
    }
    progress_.emplace(tree_.expressions.size(),tree_.statements.size(),tree_.symbols.size(),budget_);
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
      budget_.Step(); plan_.entry_counts[i + 1] = plan_.entry_counts[i] +
          !plan_.omitted[loops_.initializer_roots[i].statement.value];
    }
    PublishScopeUses(CurrentFlow());
    AnalyzeExpressions();
    const auto& flow = CurrentFlow();
    plan_.normal_stores = std::move(CurrentFacts().projection->expressions.normal_stores);
    plan_.evaluations = std::move(CurrentFacts().projection->expressions.evaluations);
    RetireFieldGuardStorage(flow);
    plan_.frame_returns_verified = flow.frame_returns_verified;
    if (plan_.frame_returns_verified && tree_.close_frame_selection) {
      for (const auto& read : tree_.close_frame_selection->reads) {
        budget_.Step();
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
        budget_.Step();
        const auto* alternate = std::get_if<LiveFrameCell>(&read.alternate);
        return !plan_.replacements[read.expression.value] && (!alternate ||
            (plan_.Storage(alternate->symbol) == alternate->symbol && !plan_.literals[alternate->symbol.value]));
      });
      if (retained) {
        auto placement = PlaceFrameMarkers(tree_, flow, selected, nullish_, budget_);
        if (placement) {
          plan_.frame_markers = std::move(placement->statements);
          plan_.frame_resets_before = std::move(placement->reset_before);
          plan_.frame_resets_return = std::move(placement->reset_return);
          plan_.frame_transfers_before = std::move(placement->transfer_before);
          plan_.frame_transfers_return = std::move(placement->transfer_return);
        }
      }
    }
    plan_.repeated_pattern_saves=std::move(CurrentFacts().projection->flow.repeated_pattern_saves);
    return Finish();
  }
 private:
  using Pass=RecoveryPass;
  enum class DeclarationPlacement {kStatement,kLoop};
  using ExpressionFacts=RecoveryExpressions;
  // All event-indexed and expression facts belong to one immutable projection.
  // A semantic commit destroys this aggregate, so adding an analysis cannot
  // accidentally omit its invalidation. Proved spelling-only edits may transfer
  // the owner's revision; an exact accepted trial may become the new owner.
  struct ProjectionFacts {
    ProjectionRevision revision;
    std::optional<RecoveryProjection> projection;
    std::optional<FlowLiveness> liveness;
    std::optional<FlowDemand> demand;
    std::optional<FlowConstants> constants;
    std::optional<FlowCopies> copies;
    std::optional<FlowStatements> statements;
    std::optional<FlowCycles> cycles;
    std::size_t admitted_bytes=0;
    std::optional<std::vector<FlowValueEquation>> binding_equations;
    std::optional<bool> private_reads;
  };
  std::span<const std::uint8_t> InitializedReads() const {
    return CurrentProjection().initialized_reads;
  }
  ProjectionFacts& CurrentFacts() const {
    RequireAnalysis();
    if(!facts_)facts_.emplace(ProjectionFacts{schedule_.Revision(),{},{},{},{},{},{},{}});
    schedule_.RequireCurrent(facts_->revision);
    return *facts_;
  }
  // The first write enters a one-way commit phase. Analysis cannot observe a
  // partly applied batch, and scheduling derives changes from the revision,
  // never a hand-maintained boolean returned by an individual pass.
  void RetainFacts(RecoveryFactSet required) const {
    RequireAnalysis();if(!facts_)return;
    schedule_.RequireCurrent(facts_->revision);
    const auto retain=[&](RecoveryFact kind,auto& product,std::optional<std::size_t> retained={}) {
      if(required.Contains(kind)||!product)return;
      const auto bytes=retained.value_or(product->allocated_bytes);
      RequireTree(bytes<=facts_->admitted_bytes,TreeStructureError::kOwnership);
      product.reset();facts_->admitted_bytes-=bytes;budget_.Release(bytes);
    };
    // Callers have ended their borrows of the optional products at this
    // boundary. The immutable projection and its revision remain owned.
    // Allowed queries still follow RequiredFacts.
    retain(RecoveryFact::kLiveness,facts_->liveness,
        facts_->liveness ? facts_->liveness->RetainedBytes() : 0);
    retain(RecoveryFact::kDemand,facts_->demand,
        facts_->demand ? facts_->demand->RetainedBytes() : 0);
    retain(RecoveryFact::kConstants,facts_->constants);
    retain(RecoveryFact::kCopies,facts_->copies);
    retain(RecoveryFact::kStatements,facts_->statements);
    retain(RecoveryFact::kCycles,facts_->cycles);
    if(facts_->binding_equations && !required.Contains(RecoveryFact::kConstants) &&
        !required.Contains(RecoveryFact::kCopies)) {
      const auto bytes=facts_->binding_equations->capacity()*sizeof(FlowValueEquation);
      RequireTree(bytes<=facts_->admitted_bytes,TreeStructureError::kOwnership);
      facts_->binding_equations.reset();
      facts_->admitted_bytes-=bytes;
      budget_.Release(bytes);
    }
  }
  void RunStage() {
    worklist_.emplace(schedule_.CurrentStage());
    for(;;) {
      budget_.Step();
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
    budget_.Step();
    while(const auto prerequisite=schedule_.Prerequisite(barrier))RunPassOnce(*prerequisite);
    schedule_.Arrive(barrier);
  }
  std::size_t PassStorage() const {
    return BindingStorage(plan_)+changes_.AllocatedBytes()+
        (facts_?facts_->admitted_bytes:0)+
        (original_preferences_?original_preferences_->allocated_bytes:0)+
        (committed_projection_?committed_projection_->retained_bytes:0)+
        (retirement_?retirement_->capacity()*sizeof(BindingElision):0);
  }
  bool RunPassOnce(Pass pass) {
    ++cost_.attempts;
    const bool grammar=schedule_.CurrentStage()==RecoveryStage::kGrammar;
    budget_.Step();changes_.Clear();schedule_.Start(pass);const auto before=schedule_.Revision();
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
    // Only these owners can change capacity during a pass. Census vectors are
    // fixed before scheduling. Charge temporary proposals at peak while live,
    // then release them after the pass returns; revision caches and journal
    // capacity survive. Cumulative work never receives credit on destruction.
    const auto owned_before=PassStorage();
    RequireTree(owned_before<=budget_.ActiveBytes(),TreeStructureError::kOwnership);
    const auto fixed_bytes=budget_.ActiveBytes()-owned_before;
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
      std::size_t bytes=0;
      {
        const auto normalized=NormalizeBindingProjection(tree_.symbols.size(),plan_.aliases,plan_.storage,budget_);
        if(normalized) {
          bytes=(normalized->aliases.capacity()+normalized->storage.capacity())*sizeof(std::optional<SymbolId>);
          EditTable<RecoveryField::kAliases>(normalized->aliases);
          EditTable<RecoveryField::kStorage>(normalized->storage);
        }
      }
      // Journal capacity may grow while canonical targets are published.
      // Only the normalization's owned arrays are temporary (released below).
      budget_.Release(bytes);
    }
    RequireTree(WritableDomains(pass).Contains(changes_.Domains()),TreeStructureError::kOwnership);
    RequireTree((schedule_.Revision().value!=before.value)==!changes_.Empty(),TreeStructureError::kOwnership);
    progress_->Accept(changes_.Entries(),grammar,budget_);
    const auto owned_after=PassStorage();
    RequireTree(fixed_bytes<=budget_.ActiveBytes()&&owned_after<=budget_.ActiveBytes()-fixed_bytes,TreeStructureError::kOwnership);
    budget_.Release(budget_.ActiveBytes()-fixed_bytes-owned_after);
    const bool changed=schedule_.Finish();
    cost_.commits+=changed;
    if(committed_projection_) {
      RequireTree(changed&&!facts_,TreeStructureError::kOwnership);
      facts_.emplace(ProjectionFacts{schedule_.Revision(),{},{},{},{},{},{},{}});
      facts_->admitted_bytes=committed_projection_->retained_bytes;
      facts_->projection=std::move(committed_projection_);committed_projection_.reset();
    }
    if(worklist_)worklist_->Changed(changes_.Domains());
    return changed;
  }
  template<RecoveryField field,class Value>
  void Edit(typename RecoveryFieldTraits<field>::Site site,Value value) {
    changes_.Write<field>(plan_,site,std::move(value),budget_,[&]{BeginCommit();});
  }
  template<RecoveryField field,class Values>
  void EditTable(const Values& values) {
    for(std::size_t i=0;i<values.size();++i)
      Edit<field>(typename RecoveryFieldTraits<field>::Site{static_cast<std::uint32_t>(i)},values[i]);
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
    const auto bytes=facts_?facts_->admitted_bytes:0;
    facts_.reset();
    budget_.Release(bytes);
  }
  void RequireAnalysis() const {schedule_.RequireAnalysis();}
  struct DeclarationCandidate {
    DeclarationSite site;
    ExprId assignment;
    FlowPoint completion;
  };
  std::vector<std::optional<DeclarationCandidate>> DeclarationCandidates() const {
    std::vector<std::optional<DeclarationCandidate>> candidates;
    budget_.Array(candidates,uses_.size());
    bool candidate=false;
    for(const auto& use:uses_) {
      budget_.Step();candidate |= use.declaration && !use.escaped && !use.generation_storage;
    }
    if(!candidate)return candidates;
    const auto& flow=CurrentFlow();
    const auto& expressions=AnalyzeExpressions();
    std::size_t order_bytes=0;
    {
      std::optional<FlowDominance> order;
      std::optional<SymbolId> single;
      for(const auto& definition:flow.definitions) {
        budget_.Step();const auto& use=uses_[definition.binding.value];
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
        auto& selected=candidates[definition.binding.value];
        if (!single) {
          single = definition.binding;
          selected = choice;
          continue;
        }
        if (!order) {
          auto analyzed=AnalyzeFlowDominance(flow,budget_.Remaining());
          if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
          order.emplace(std::get<FlowDominance>(std::move(analyzed)));
          budget_.Admit(order->allocated_bytes,1);
          budget_.Step(order->work);
          order_bytes=order->allocated_bytes;
        }
        const auto position=order->tree.nodes[definition.point.value].begin;
        const auto previous=selected?order->tree.nodes[selected->completion.value].begin:0;
        // An ancestor precedes its descendants in dominator preorder. A valid
        // initializer must dominate every write, including other candidates;
        // therefore only the earliest candidate can satisfy all references.
        // Prefer reachable candidates; unreachable syntax has no order demand.
        if(!selected || (position && (!previous || position<previous)))
          selected=choice;
      }
      // A single completion needs only the absence of a bypass path.
      // Several completions share one dominator tree and its preorder.
      if (!order) {
        if (single) {
          auto& selected = candidates[single->value];
          if (HasReferenceBypassing(flow, *single, selected->completion, budget_)) selected.reset();
        }
        return candidates;
      }
      for(const auto& reference:flow.references) {
        budget_.Step();auto& selected=candidates[reference.binding.value];
        if(selected && order->tree.nodes[reference.point.value].begin &&
            !order->Dominates(selected->completion,reference.point))selected.reset();
      }
    }
    // Candidates retain stable occurrence IDs. Release the placement proof
    // before constructing the independent proposal.
    budget_.Release(order_bytes);
    return candidates;
  }
  void Declarations(DeclarationPlacement placement) {
    RequireAnalysis();
    const auto candidates=DeclarationCandidates();
    std::optional<std::vector<BindingExtent>> extents;
    const RecoveryFlow* flow = nullptr;
    std::vector<DeclarationEdit> proposed;
    std::size_t count=0;
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      budget_.Step(); const auto& use = uses_[i];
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
      } else if(const auto& selected=candidates[i]) {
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
        if (!extents) extents.emplace(RetainedExtents());
        if (!Confined((*extents)[i],site->container)) continue;
      }
      if (proposed.empty()) budget_.Array(proposed,uses_.size());
      // Final declaration spelling consumes later writes.
      proposed[count++] = {*site,
          {SymbolId{static_cast<std::uint32_t>(i)}, *assignment, DeclarationKind::kLet},*binding.declaration};
    }
    // A native for initializer declares a single suffix. Choose it when
    // semantic root edits have settled, so retiring original declarations
    // cannot leave a live prefix assignment without its cell.
    std::vector<std::uint8_t> prefix;
    if(count && placement==DeclarationPlacement::kLoop) {
      const auto before=budget_.ActiveBytes();
      [&] {
        std::vector<std::optional<BindingInitializer>> trial;
        budget_.Array(trial,plan_.statements.size());
        std::copy(plan_.statements.begin(),plan_.statements.end(),trial.begin());
        for(std::size_t i=0;i<count;++i){budget_.Step();trial[proposed[i].previous.value].reset();trial[proposed[i].site.statement.value]=proposed[i].initializer;}
        auto candidate=BindingPlanView{plan_};candidate.statements=trial;
        const auto entries=LoopDeclarationsFor(candidate);
        budget_.Array(prefix,plan_.statements.size());
        for(const auto& entry:entries.entries){budget_.Step();if(!entry.loop)prefix[entry.statement.value]=1;}
      }();
      budget_.Release(budget_.ActiveBytes()-before-prefix.capacity()*sizeof(std::uint8_t));
    }
    std::size_t accepted=0;
    for(std::size_t i=0;i<count;++i) {
      budget_.Step();if(prefix.empty() || !prefix[proposed[i].site.statement.value])proposed[accepted++]=proposed[i];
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
      budget_.Step();
      changes_.WriteIndexed<RecoveryField::kDeclarationSites>(declaration_sites_,edit.initializer.symbol,
          edit.site,budget_,[&]{BeginCommit();});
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
    const auto before=budget_.ActiveBytes();
    std::optional<RecoveryProjection> accepted;
    [&] {
      std::vector<std::optional<BindingInitializer>> statements;
      std::vector<std::optional<DeclarationSite>> sites;
      std::vector<std::uint8_t> omitted,moved;
      std::vector<std::optional<DeclarationValue>> values;
      std::vector<std::optional<DeclarationCompletion>> completions;
      budget_.Array(statements,plan_.statements.size());budget_.Array(sites,declaration_sites_.size());
      budget_.Array(omitted,plan_.omitted.size());budget_.Array(values,plan_.declaration_values.size());
      budget_.Array(completions,plan_.declaration_completions.size());budget_.Array(moved,uses_.size());
      std::copy(plan_.statements.begin(),plan_.statements.end(),statements.begin());
      std::copy(declaration_sites_.begin(),declaration_sites_.end(),sites.begin());
      std::copy(plan_.omitted.begin(),plan_.omitted.end(),omitted.begin());
      std::copy(plan_.declaration_values.begin(),plan_.declaration_values.end(),values.begin());
      std::copy(plan_.declaration_completions.begin(),plan_.declaration_completions.end(),completions.begin());
      for(const auto& edit:edits) {
        budget_.Step();const auto binding=edit.initializer.symbol;
        statements[edit.previous.value].reset();
        statements[edit.site.statement.value]=edit.initializer;sites[binding.value]=edit.site;
        RetireDeclaration(edit.previous,omitted,values,completions);
        // The existing captured-cell prerequisite remains transitional: this
        // ordinary-unit proof does not certify closure cell reconstruction.
        if(!uses_[binding.value].escaped)moved[plan_.Storage(binding).value]=1;
      }
      auto view=BindingPlanView{plan_};view.statements=statements;view.omitted=omitted;
      view.declaration_values=values;view.declaration_completions=completions;
      auto prepared = TryBuildProjectedFlow(view, sites);
      // The previous declaration placement has a committed proof. A new
      // throw or bypass between a snapshot and its expression rejects this
      // transaction before any declarations or revision facts are changed.
      if (!prepared) return;
      auto& trial = *prepared;
      for(const auto& edit:edits) {
        budget_.Step();
        const auto& binding=trial.flow.bindings[plan_.Storage(edit.initializer.symbol).value];
        if(binding.declaration!=edit.site.statement)return;
      }
      // Trial publication already solved lexical reads together with value,
      // effect and completion dependencies. Never reconstruct a second proof
      // here; statement and expression reads share the event certificate.
      for(const auto& reference:trial.flow.references) {
        budget_.Step();
        if(moved[reference.binding.value] && reference.kind==FlowReferenceKind::kRead &&
            trial.flow.events[reference.point.value].read_completion!=FlowReadCompletion::kInitialized)return;
      }
      std::vector<SourceNameQuery> queries;
      RequireTree(trial.flow.references.size()<=std::numeric_limits<std::size_t>::max()-trial.flow.names.size(),TreeStructureError::kResourceLimit);
      budget_.Array(queries,trial.flow.references.size()+trial.flow.names.size());std::size_t at=0;
      for(const auto& reference:trial.flow.references){budget_.Step();queries[at++]={reference.binding,reference.owner};}
      for(const auto& name:trial.flow.names){budget_.Step();queries[at++]={name.name,name.owner};}
      const auto original_names=ResolveNames(current,queries);
      const auto trial_names=ResolveNames(trial.flow,queries);
      for(std::size_t i=0;i<queries.size();++i) {
        budget_.Step();
        const auto* binding=std::get_if<SymbolId>(&queries[i].name);
        if((binding&&moved[binding->value]) || original_names[i]==SourceNameResolution::kResolved)
          if(trial_names[i]!=SourceNameResolution::kResolved)return;
      }
      accepted=std::move(trial);
    }();
    // All borrowed views and trial scratch are destroyed. An accepted joint
    // product remains owned until exact commit; a rejected one retains nothing.
    budget_.Release(budget_.ActiveBytes()-before-(accepted?accepted->retained_bytes:0));return accepted;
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
    for(std::size_t i=0;i<plan_.statements.size();++i){budget_.Step();candidate |= eligible(i);}
    if(!candidate)return;
    const auto& flow=CurrentFlow();const auto& expressions=AnalyzeExpressions();
    std::vector<std::size_t> writes;std::vector<std::optional<ExprId>> initializers;
    budget_.Array(writes,uses_.size());budget_.Array(initializers,uses_.size());
    for(const auto& reference:flow.references) {
      budget_.Step();if(reference.kind==FlowReferenceKind::kWrite)++writes[reference.binding.value];
    }
    for(const auto& definition:flow.definitions) {
      budget_.Step();if(definition.kind==FlowDefinitionKind::kInitializer)
        initializers[definition.binding.value]=definition.write;
    }
    std::vector<StmtId> proposed;budget_.Array(proposed,plan_.statements.size());std::size_t count=0;
    for(std::size_t i=0;i<plan_.statements.size();++i) {
      budget_.Step();if(!eligible(i))continue;
      const auto& declaration=*plan_.statements[i];const auto root=plan_.Storage(declaration.symbol);
      if(writes[root.value]==1 && initializers[root.value]==expressions.roots[declaration.assignment.value])
        proposed[count++]={static_cast<std::uint32_t>(i)};
    }
    // This changes only declaration spelling after the storage/lifetime plan
    // is final. No initializer, write, scope or evaluation is removed here.
    for(std::size_t i=0;i<count;++i) {
      budget_.Step();SetDeclarationKind(proposed[i],abcd::source::DeclarationKind::kConst);
    }
  }
  LoopDeclarations LoopDeclarationsFor(BindingPlanView candidate) const {
    RequireAnalysis();
    schedule_.RequireFact(RecoveryFact::kLoopEntries);
    const auto planned=PlanLoopDeclarations(loops_,candidate,original_declarations_,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
    auto delta=std::get<LoopDeclarations>(std::move(planned));
    budget_.Admit(delta.allocated_bytes,1);budget_.Step(delta.work);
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

    for(const auto& start:delta.starts){budget_.Step();Edit<RecoveryField::kLoopDeclarations>(start.loop,start.first);}
    for(const auto& declarator:delta.declarators) {
      budget_.Step();SetDeclarationKind(declarator.initializer,abcd::source::DeclarationKind::kLet);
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
    std::size_t capacity=0;
    for(std::size_t i=0;i<tree_.expressions.size();++i) {
      budget_.Step();if(!plan_.replacements[i] &&
          (std::holds_alternative<SequenceExpr>(tree_.expressions[i].expression)||
           std::holds_alternative<FlowLogicalValue>(value_equations_[i])))++capacity;
    }
    if(!capacity)return;
    const auto& facts=AnalyzeExpressions();
    const auto& flow=CurrentFlow();
    struct OperandElision { ExprId expression,value; };
    std::vector<OperandElision> proposed;budget_.Array(proposed,capacity);std::size_t count=0;
    const RecoveryExpressionInput input{plan_, value_equations_,
        std::span<const ExprId>(completions_).first(completion_count_), original_, {},
        canonical_order_ ? &*canonical_order_ : nullptr};
    {
      std::vector<std::uint8_t> retained;
      const bool has_retained = !flow.original_evaluation_demand.empty() ||
          !flow.stage_boundaries.empty() || !flow.result_stage_boundaries.empty();
      const auto propose = [&](ExprId site, ExprId kept, ExprId discarded) {
        if (has_retained) {
          // A constant branch result can make one arm unreachable. Its
          // original stage/evaluation correspondence is still needed by the
          // next projection unless an independent proof retires that port.
          if (retained.empty()) retained = IndexRetainedRecoverySubtrees(tree_, input, flow, budget_);
          if (retained[discarded.value]) return;
        }
        proposed[count++] = {site, kept};
      };
      for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
        budget_.Step();
        if (plan_.replacements[i]) continue;
        const ExprId id{static_cast<std::uint32_t>(i)};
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
      budget_.Release(retained.capacity() * sizeof(retained[0]));
    }
    for(std::size_t i=0;i<count;++i) {
      budget_.Step();const auto& edit=proposed[i];
      Edit<RecoveryField::kReplacements>(edit.expression,edit.value);
    }
  }
  void ProjectStatementValues() {
    const auto& facts=CurrentStatements();const auto& flow=CurrentFlow();
    struct Proposal {StmtId statement;ExprId value;};
    std::vector<Proposal> proposed;budget_.Array(proposed,flow.statement_order.size());std::size_t count=0;
    for(const auto id:flow.statement_order) {
      budget_.Step();const auto& statement=*flow.statement_semantics[id.value];
      if(statement.entry_value&&!plan_.statement_values[id.value]&&facts.residuals[id.value].Inert())
        proposed[count++]={id,*statement.entry_value};
    }
    for(std::size_t i=0;i<count;++i){budget_.Step();const auto& edit=proposed[i];Edit<RecoveryField::kStatementValues>(edit.statement,edit.value);}
  }
  void OmitInertStatements() {
    const auto omitted = PlanInertStatements(CurrentStatements());
    // The pass publishes a complete proposal before changing the projection.
    // No subsequent statement observes a partly applied omission batch.
    for (const auto statement : omitted) {
      budget_.Step(); Edit<RecoveryField::kOmissions>(statement,1);
    }
  }
  std::size_t ProjectionCapacity() {
    RequireTree(cells_.captures.size()<=std::numeric_limits<std::size_t>::max()-tree_.expressions.size(),TreeStructureError::kResourceLimit);
    return tree_.expressions.size()+cells_.captures.size();
  }
  struct FieldOperandMove {
    SnapshotMove move;
    FlowSnapshotOperand operand;
    StmtId source_owner, field;
  };
  std::size_t CollectFieldOperandMoves(const RecoveryFlow& flow,
      std::vector<FieldOperandMove>& candidates, std::span<SnapshotMove> moves,
      std::span<StmtId> source_owners, std::vector<SourceRetentionDemand>& dependencies) {
    if (candidates.empty()) return 0;
    std::vector<std::size_t> order;
    budget_.Array(order, tree_.statements.size());
    for (std::size_t i = 0; i < flow.statement_order.size(); ++i) {
      budget_.Step();
      order[flow.statement_order[i].value] = i;
    }
    std::ranges::sort(candidates, [&](const auto& a, const auto& b) {
      budget_.Step();
      return std::pair{a.field, order[a.operand.initializer.value]} <
          std::pair{b.field, order[b.operand.initializer.value]};
    });
    std::vector<FlowSnapshotOperand> sequence;
    std::vector<std::uint8_t> visits;
    budget_.Array(sequence, candidates.size());
    budget_.Array(visits, flow.events.size());
    RequireTree(candidates.size() <= std::numeric_limits<std::size_t>::max() / 2,
                TreeStructureError::kResourceLimit);
    budget_.Array(dependencies, candidates.size() * 2);
    std::size_t count = 0, dependency_count = 0;
    for (std::size_t begin = 0; begin < candidates.size();) {
      auto end = begin;
      do {
        budget_.Step();
        sequence[end - begin] = candidates[end].operand;
        ++end;
      } while (end < candidates.size() && candidates[end].field == candidates[begin].field);
      if (ProveSnapshotOperandOrder(flow, std::span(sequence).first(end - begin), visits, budget_)) {
        for (auto i = begin; i < end; ++i) {
          budget_.Step();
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
    for(std::size_t i=0;i<uses_.size();++i){budget_.Step();candidate |= eligible(i);}
    if(!candidate)return;
    const auto& flow=CurrentFlow();
    const auto covered=AnalyzeFlowReadCoverage(flow,CurrentLiveness(),budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&covered))throw *error;
    const auto& coverage=std::get<FlowReadCoverage>(covered);
    budget_.Admit(coverage.allocated_bytes,1);budget_.Step(coverage.work);
    std::vector<const FlowDefinition*> definitions;
    budget_.Array(definitions,uses_.size());
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      budget_.Step();const auto& definition=flow.definitions[i];
      if(coverage.definitions[i] && definition.value && (definition.write || definition.declaration) &&
          (definition.kind==FlowDefinitionKind::kAssignment||definition.kind==FlowDefinitionKind::kInitializer))
        definitions[definition.binding.value]=&definition;
    }
    std::vector<const FlowReference*> reads,stores;
    std::vector<std::size_t> counts, write_counts;
    std::vector<std::uint8_t> bound;
    std::vector<std::optional<StmtId>> scope_containers, environments;
    budget_.Array(reads, uses_.size()); budget_.Array(counts, uses_.size());
    budget_.Array(stores,uses_.size());budget_.Array(write_counts,uses_.size());
    for(const auto& reference:flow.references) {
      budget_.Step();switch(reference.kind) {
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
        auto analyzed=AnalyzeFlowMotion(flow,CurrentLiveness(),budget_.Remaining());
        if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
        motion=std::get<FlowMotion>(std::move(analyzed));
        budget_.Admit(motion->allocated_bytes,1);budget_.Step(motion->work);
      }
      return *motion;
    };
    std::vector<SnapshotMove> proposed;
    std::vector<FieldOperandMove> field_operands;
    std::size_t field_count = 0;
    std::vector<StmtId> source_owners;budget_.Array(source_owners,uses_.size());
    budget_.Array(proposed,uses_.size());std::size_t count=0;
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      budget_.Step();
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
      // Array rest collection expands into statements. Preserve both the
      // collection result and its acquired iterator record at their owners.
      const auto* pattern=std::get_if<ArrayPatternExpr>(&tree_.expressions[definition.value->value].expression);
      budget_.Step(std::bit_width(rest_record_reads_.size()));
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
        const auto field_owner = reads[i]->owner;
        const auto* field = field_owner ?
            std::get_if<ExpressionStmt>(&tree_.statements[field_owner->value].statement) : nullptr;
        const auto* receiver = std::get_if<ThisExpr>(&tree_.expressions[definition.value->value].expression);
        // A native field has no storage in the surrounding initializer
        // block. Its fixed method receiver may be read at the field even
        // when its private copy was interleaved with another operand's save.
        if (!field || !std::holds_alternative<FieldDefinitionExpr>(tree_.expressions[field->expression.value].expression))
          continue;
        if (!receiver || receiver->owner != tree_.owner || tree_.callable != CallableKind::kMethod ||
            AnalyzeExpressions().evaluations[definition.value->value] != ExpressionEvaluation::kInert) {
          // Native fields cannot see the locals of a preceding static block.
          // A sequence of private initializers can instead supply the field
          // operands together if their entire evaluation order is conserved.
          if (count == 0 && definition.kind == FlowDefinitionKind::kInitializer &&
              definition.declaration == owner && definition.effect == FlowWriteEffect::kInert &&
              !uses_[i].named_creation && statement != *field_owner) {
            if (field_operands.empty()) budget_.Array(field_operands, uses_.size());
            field_operands[field_count++] = {move,
                {statement, *definition.value, definition.point, reads[i]->point, *stores[i]->exceptions},
                *old_owner, *field_owner};
          }
          continue;
        }
      }
      source_owners[count]=*old_owner;
      proposed[count++]=move;
    }
    std::vector<SourceRetentionDemand> field_dependencies;
    if (count == 0 && field_count) {
      field_operands.resize(field_count);
      count = CollectFieldOperandMoves(flow, field_operands, proposed, source_owners, field_dependencies);
    }
    if(!count)return;
    // Environment signatures are consumed only by actual motion proposals.
    // A failed/no-candidate refresh does not allocate or rebuild this index.
    budget_.Array(bound, tree_.statements.size());
    budget_.Array(scope_containers, tree_.scopes.size());
    budget_.Array(environments, tree_.statements.size());
    for (std::size_t i = 0; i < next_container_; ++i) {
      budget_.Step(); const auto id = container_order_[i];
      if (const auto* block = std::get_if<BlockStmt>(&tree_.statements[id.value].statement))
        scope_containers[block->scope.value] = id;
    }
    // Include both original lexical bindings and prospective native declarations.
    // Empty scopes have the same environment signature. This proves all names,
    // including free names of created closures, without a subtree walk per copy.
    for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
      budget_.Step(); const auto& use = uses_[i];
      if (use.declaration && (plan_.omitted[use.declaration->value] ||
          plan_.declaration_values[use.declaration->value])) continue;
      if (const auto owner = scope_containers[tree_.symbols[i].scope.value]) bound[owner->value] = 1;
    }
    for (std::size_t i = 0; i < plan_.statements.size(); ++i) {
      budget_.Step(); if (!plan_.statements[i]) continue;
      const auto& site=declaration_sites_[plan_.statements[i]->symbol.value];
      if(site)bound[site->container.value]=1;
    }
    for (std::size_t i = 0; i < next_container_; ++i) {
      budget_.Step(); const auto id = container_order_[i]; const auto parent = container_parents_[id.value];
      environments[id.value] = bound[id.value] || !parent ? id : environments[parent->value];
    }
    proposed.resize(count);
    std::vector<SnapshotSelection> selections;budget_.Array(selections,count);
    std::fill(selections.begin(),selections.end(),SnapshotSelection::kForward);
    const auto prepare=[&]() {
      auto planned=PlanSnapshotProjection(plan_,proposed,selections,undefined_value_,budget_.Remaining());
      if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
      auto delta=std::get<SnapshotProjection>(std::move(planned));
      budget_.Admit(delta.allocated_bytes,1);budget_.Step(delta.work);return delta;
    };
    const auto verify = [&](const RecoveryProjection& trial) {
      std::vector<SourceNameQuery> queries;
      RequireTree(trial.flow.references.size()<=std::numeric_limits<std::size_t>::max()-trial.flow.names.size(),TreeStructureError::kResourceLimit);
      budget_.Array(queries,trial.flow.references.size()+trial.flow.names.size());std::size_t size=0;
      for(const auto& reference:trial.flow.references) {
        budget_.Step();const auto* expression=std::get_if<ExprId>(&reference.site);if(!expression)continue;
        if(trial.flow.expression_transports[expression->value])queries[size++]={reference.binding,reference.owner};
      }
      for(const auto& name:trial.flow.names) {
        budget_.Step();if(trial.flow.expression_transports[name.site.value])queries[size++]={name.name,name.owner};
      }
      queries.resize(size);const auto resolved=ResolveNames(trial.flow,queries);
      // The indexed closure certifies this exact selected projection. A proof
      // inconsistency is a typed model error, never an optimistic subset commit.
      for(const auto resolution:resolved){budget_.Step();RequireTree(resolution==SourceNameResolution::kResolved,TreeStructureError::kOwnership);}
    };
    const auto select = [&](const RecoveryProjection& trial) {
      const auto& projected=trial.flow;
      RequireTree(count <= std::numeric_limits<std::size_t>::max() - field_dependencies.size(),
                  TreeStructureError::kResourceLimit);
      std::vector<SourceRetentionDemand> demands;
      budget_.Array(demands, count + field_dependencies.size());
      std::copy(field_dependencies.begin(), field_dependencies.end(), demands.begin());
      budget_.Step(field_dependencies.size());
      std::size_t demand_count = field_dependencies.size();
      const auto retain=[&](SymbolId binding){demands[demand_count++]={binding,{}};};
      for(std::size_t i=0;i<count;++i) {
        budget_.Step();const auto& action=proposed[i];const auto root=projected.expression_transports[action.value.value];
        if(!root){retain(action.binding);continue;}
        const auto owner=projected.expression_owners[action.value.value];
        if(!owner||!statement_owners_[owner->value]){retain(*root);continue;}
        const auto environment=statement_owners_[owner->value];
        if(environments[source_owners[i].value]!=environments[environment->value]&&
            trial.expressions.lexical[action.value.value]==LexicalDependency::kEnclosingEnvironment)retain(*root);
      }
      demands.resize(demand_count);
      auto analyzed=PlanSnapshotRetention(flow,projected,proposed,demands,budget_.Remaining());
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      auto retirement=std::get<SnapshotRetention>(std::move(analyzed));
      budget_.Admit(retirement.allocated_bytes,1);budget_.Step(retirement.work);
      std::copy(retirement.selections.begin(),retirement.selections.end(),selections.begin());
    };
    // Selection starts from this exact immutable projection. Reuse it for
    // name verification when no move was restored; changed selections need
    // their own graph. Keep the syntax and scope checks in both routes.
    RetainFacts({});
    const auto scratch = budget_.ActiveBytes();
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
      const auto provenance_bytes = transports.capacity() * sizeof(std::optional<SymbolId>);
      RequireTree(provenance_bytes <= trial.flow.retained_bytes &&
          provenance_bytes <= trial.retained_bytes, TreeStructureError::kOwnership);
      std::vector<std::optional<SymbolId>>{}.swap(transports);
      trial.flow.retained_bytes -= provenance_bytes;
      trial.retained_bytes -= provenance_bytes;
      return VerifiedSnapshot{std::move(delta), std::move(trial)};
    };
    std::size_t forwards = 0;
    {
      auto delta = prepare();
      auto trial = BuildProjectedFlow(delta.View(plan_), declaration_sites_, delta.transported_reads);
      const auto selection_scratch = budget_.ActiveBytes();
      select(trial);
      budget_.Release(budget_.ActiveBytes() - selection_scratch);
      forwards = std::count(selections.begin(), selections.end(), SnapshotSelection::kForward);
      if (forwards == selections.size())
        accepted.emplace(check(std::move(delta), std::move(trial)));
    }
    const auto retained = accepted ? accepted->delta.allocated_bytes + accepted->projection.retained_bytes : 0;
    budget_.Release(budget_.ActiveBytes() - scratch - retained);
    if (forwards == 0) return;
    if (!accepted) {
      auto delta = prepare();
      const auto final_scratch = budget_.ActiveBytes();
      auto trial = BuildProjectedFlow(delta.View(plan_), declaration_sites_, delta.transported_reads);
      accepted.emplace(check(std::move(delta), std::move(trial)));
      budget_.Release(budget_.ActiveBytes() - final_scratch - accepted->projection.retained_bytes);
    }
    auto& final_delta = accepted->delta;
    const auto bytes=[]<class T>(const std::vector<T>& values){return values.capacity()*sizeof(T);};
    const auto old_bytes=bytes(plan_.statements)+bytes(plan_.omitted)+bytes(plan_.declaration_values)+
        bytes(plan_.declaration_completions)+bytes(plan_.replacements)+bytes(plan_.forwarded_values)+bytes(plan_.transports);
    const auto read_bytes=bytes(final_delta.transported_reads);
    EditTable<RecoveryField::kDeclarations>(final_delta.statements);
    EditTable<RecoveryField::kOmissions>(final_delta.omitted);
    EditTable<RecoveryField::kDeclarationValues>(final_delta.values);
    EditTable<RecoveryField::kDeclarationCompletions>(final_delta.completions);
    EditTable<RecoveryField::kReplacements>(final_delta.replacements);
    EditTable<RecoveryField::kForwardedValues>(final_delta.forwarded_values);
    EditTable<RecoveryField::kTransports>(final_delta.transports);
    std::move(final_delta).Publish(plan_);
    budget_.Release(old_bytes);
    std::vector<std::optional<SymbolId>>{}.swap(final_delta.transported_reads);budget_.Release(read_bytes);
    committed_projection_=std::move(accepted->projection);
  }
  std::vector<SourceNameResolution> ResolveNames(const RecoveryFlow& flow,std::span<const SourceNameQuery> queries) const {
    RequireAnalysis();auto analyzed=ResolveSourceNames(flow,queries,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    auto result=std::get<SourceNameResults>(std::move(analyzed));
    budget_.Admit(result.allocated_bytes,1);budget_.Step(result.work);return std::move(result.resolutions);
  }
  void PrepareBindingScopes() {
    budget_.Array(original_binding_scopes_, uses_.size());
    budget_.Array(private_bindings_, uses_.size());
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      budget_.Step();
      private_bindings_[i] = PrivateDefinitionStorage(i);
      has_private_bindings_ |= private_bindings_[i];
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
      std::span<const std::optional<SymbolId>> transported_reads = {}) const {
    RequireAnalysis();
    RequireTree(sites.size() == uses_.size() && checked_inputs_.has_value(), TreeStructureError::kOwnership);
    std::vector<SourceBindingScope> overlay;
    for (std::size_t i = 0; i < sites.size(); ++i) {
      budget_.Step();
      const auto& site = sites[i];
      if (!site || !candidate.statements[site->statement.value]) continue;
      if (overlay.empty()) {
        budget_.Array(overlay, original_binding_scopes_.size());
        std::copy(original_binding_scopes_.begin(), original_binding_scopes_.end(), overlay.begin());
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
    projection.checked_inputs = &*checked_inputs_;
    std::optional<LoopDeclarations> loop_declarations;
    std::optional<LoopEntryProjection> loop_entries;
    std::size_t loop_bytes=0;
    if(!loops_.initializer_roots.empty()) {
      const auto before=budget_.ActiveBytes();
      if(original_&&!original_->object_rests.empty()) {
        auto planned=PlanLoopDeclarations(loops_,candidate,original_declarations_,budget_.Remaining());
        if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
        loop_declarations=std::get<LoopDeclarations>(std::move(planned));
        budget_.Admit(loop_declarations->allocated_bytes,1);budget_.Step(loop_declarations->work);
      } else loop_declarations=LoopDeclarationsFor(candidate);
      if(!loop_declarations->entries.empty()) {
        auto adapted=ProjectLoopEntryFlow(*loop_declarations,candidate.statements,candidate.declaration_completions,
            original_binding_scopes_,projection.source_scopes,loop_entry_occurrences_,budget_.Remaining());
        if(const auto* error=std::get_if<TreeStructureError>(&adapted))throw *error;
        loop_entries=std::get<LoopEntryProjection>(std::move(adapted));
        budget_.Admit(loop_entries->allocated_bytes,1);budget_.Step(loop_entries->work);
        candidate.statements=loop_entries->initializers;
        candidate.declaration_completions=loop_entries->completions;
        projection.source_scopes.bindings=loop_entries->bindings;
        projection.source_scopes.occurrences=loop_entries->occurrences;
        projection.source_scopes.loop_allocations=loop_entries->allocations;
        projection.source_scopes.loop_owners=loop_entries->owners;
      }
      loop_bytes=budget_.ActiveBytes()-before;
    }
    const RecoveryExpressionInput input{candidate,value_equations_,
        std::span<const ExprId>(completions_).first(completion_count_), original_, {},
        canonical_order_ ? &*canonical_order_ : nullptr};
    auto prepared = TryPrepareRecoveryProjection(tree_, projection, input, budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&prepared))throw *error;
    std::optional<RecoveryProjection> result;
    ++cost_.projections;
    if (const auto* rejected = std::get_if<UnpairedExceptionStages>(&prepared)) {
      budget_.Admit(rejected->allocated_bytes, 1); budget_.Step(rejected->work);
      budget_.Release(rejected->allocated_bytes);
      cost_.nodes += rejected->nodes;
      cost_.edges += rejected->edges;
    } else {
      auto completed = std::get<RecoveryProjection>(std::move(prepared));
      cost_.nodes += completed.flow.events.size(); cost_.edges += completed.flow.ActiveEdgeCount();
      budget_.Admit(completed.allocated_bytes, 1); budget_.Step(completed.work);
      RequireTree(completed.retained_bytes <= completed.allocated_bytes, TreeStructureError::kOwnership);
      budget_.Release(completed.allocated_bytes - completed.retained_bytes);
      result = std::move(completed);
    }
    // The prepared graph owns all facts it publishes. No borrowed projection
    // span survives; release temporary ownership only after destruction. The
    // cache's charge must not include the joint solver's former peak or these
    // adapter arrays. The peak check above still includes every live owner.
    loop_entries.reset();loop_declarations.reset();budget_.Release(loop_bytes);
    const auto overlay_bytes = overlay.capacity() * sizeof(SourceBindingScope);
    std::vector<SourceBindingScope>{}.swap(overlay);
    budget_.Release(overlay_bytes);
    return result;
  }
  const RecoveryProjection& CurrentProjection() const {
    schedule_.RequireFact(RecoveryFact::kFlow);
    auto& facts=CurrentFacts();
    if(!facts.projection) {
      // Publish only the completed joint product. Publishing conservative
      // expressions first would let a later flow query change the precision
      // seen by an in-progress pass without advancing its revision.
      const auto before=budget_.ActiveBytes();
      auto prepared=BuildProjectedFlow(plan_,declaration_sites_);
      facts.admitted_bytes+=budget_.ActiveBytes()-before;
      if(!original_preferences_) {
        RequireTree(schedule_.Revision().value==0,TreeStructureError::kOwnership);
        // Immutable baseline analysis, not a plan edit or a reusable proof of
        // current equality/interference. Keep its ownership outside revision
        // caches: deleting a copy must not delete its storage preference.
        auto preferences=FindBindingPreferences(prepared.flow,budget_.Remaining());
        if(const auto* error=std::get_if<TreeStructureError>(&preferences))throw *error;
        original_preferences_=std::get<BindingPreferences>(std::move(preferences));
        budget_.Admit(original_preferences_->allocated_bytes,1);budget_.Step(original_preferences_->work);
      }
      facts.projection.emplace(std::move(prepared));
    }
    return *facts.projection;
  }
  const RecoveryFlow& CurrentFlow() const {return CurrentProjection().flow;}
  const FlowCycles& CurrentCycles() const {
    schedule_.RequireFact(RecoveryFact::kCycles);auto& facts=CurrentFacts();
    if(!facts.cycles) {
      auto analyzed=AnalyzeFlowCycles(CurrentFlow(),budget_.Remaining());
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      facts.cycles=std::get<FlowCycles>(std::move(analyzed));
      budget_.Admit(facts.cycles->allocated_bytes,1);budget_.Step(facts.cycles->work);
      facts.admitted_bytes+=facts.cycles->allocated_bytes;
    }
    return *facts.cycles;
  }
  const FlowStatements& CurrentStatements() const {
    schedule_.RequireFact(RecoveryFact::kStatements);auto& facts=CurrentFacts();
    if(!facts.statements) {
      const auto& flow=CurrentFlow();bool needed=false;
      for(const auto& statement:flow.statement_semantics){budget_.Step();needed|=statement&&statement->repeat_point.has_value();}
      const FlowCycles absent;const auto& cycles=needed?CurrentCycles():absent;
      const auto* demand = flow.discarded.empty() ? nullptr : &CurrentDemand();
      auto analyzed = AnalyzeFlowStatements(flow, cycles, budget_.Remaining(), demand);
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      facts.statements=std::get<FlowStatements>(std::move(analyzed));
      budget_.Admit(facts.statements->allocated_bytes,1);budget_.Step(facts.statements->work);
      facts.admitted_bytes+=facts.statements->allocated_bytes;
    }
    return *facts.statements;
  }
  const FlowLiveness& CurrentLiveness() const {
    schedule_.RequireFact(RecoveryFact::kLiveness);
    auto& facts=CurrentFacts();
    if(facts.liveness)return *facts.liveness;
    const auto& flow=CurrentFlow();
    auto analyzed=AnalyzeFlowLiveness(flow,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    facts.liveness=std::get<FlowLiveness>(std::move(analyzed));
    cost_.live_facts+=facts.liveness->live_in.size();
    budget_.Admit(facts.liveness->allocated_bytes,1);budget_.Step(facts.liveness->work);
    const auto retained=facts.liveness->RetainedBytes();
    budget_.Release(facts.liveness->allocated_bytes-retained);
    facts.admitted_bytes+=retained;return *facts.liveness;
  }
  const FlowDemand& CurrentDemand() const {
    schedule_.RequireFact(RecoveryFact::kDemand);
    auto& facts=CurrentFacts();
    if(!facts.demand) {
      auto analyzed=AnalyzeFlowDemand(CurrentFlow(),budget_.Remaining());
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      facts.demand=std::get<FlowDemand>(std::move(analyzed));
      budget_.Admit(facts.demand->allocated_bytes,1);budget_.Step(facts.demand->work);
      const auto retained=facts.demand->RetainedBytes();
      budget_.Release(facts.demand->allocated_bytes-retained);
      facts.admitted_bytes+=retained;
    }
    return *facts.demand;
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
    auto proposed=PlanDefinitionElisions(flow,demand,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&proposed))throw *error;
    const auto& delta=std::get<DefinitionElisions>(proposed);
    budget_.Admit(delta.allocated_bytes,1);budget_.Step(delta.work);
    if (delta.Empty()) return;
    // Compute retirement for the syntax that survives this edit. Keep only
    // owned actions for the next ordered pass. The flow, its demands and every
    // completion proof are invalidated normally on the first write.
    std::optional<std::vector<BindingElision>> retirement;
    auto planned = FindUnusedBindings(flow, demand, delta, budget_.Remaining());
    if (auto* product = std::get_if<BindingElisions>(&planned)) {
      budget_.Admit(product->allocated_bytes, 1);
      budget_.Step(product->work);
      budget_.Release(product->allocated_bytes - product->declarations.capacity()*sizeof(BindingElision));
      retirement.emplace(std::move(product->declarations));
    } else {
      // A large edit can leave too little scratch beside the old graph.
      // The next pass can run independently after that graph is released.
      const auto error = std::get<TreeStructureError>(planned);
      if (error != TreeStructureError::kResourceLimit) throw error;
    }
    for (const auto statement:delta.statements) {budget_.Step();Edit<RecoveryField::kOmissions>(statement,1);}
    for(const auto& write:delta.writes) {
      budget_.Step();std::visit([&](auto site) {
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
      budget_.Step();const auto& native=plan_.statements[value.statement.value];
      const auto declaration=native?native->declaration:tree_.symbols[value.binding.value].declaration;
      Edit<RecoveryField::kDeclarationCompletions>(value.statement,DeclarationCompletion{value.binding,value.evaluation,declaration});
    }
    if (!changes_.Empty()) retirement_ = std::move(retirement);
  }
  void DiscardDeclaration(StmtId statement) {
    auto omitted=plan_.omitted[statement.value];auto value=plan_.declaration_values[statement.value];
    auto completion=plan_.declaration_completions[statement.value];
    RetireDeclaration(StmtId{0},std::span(&omitted,1),std::span(&value,1),std::span(&completion,1));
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
      auto proposed = FindUnusedBindings(flow, CurrentDemand(), budget_.Remaining());
      if (const auto* error = std::get_if<TreeStructureError>(&proposed)) throw *error;
      auto delta = std::get<BindingElisions>(std::move(proposed));
      budget_.Admit(delta.allocated_bytes, 1);
      budget_.Step(delta.work);
      retirement.emplace(std::move(delta.declarations));
    }
    // The proposal owns its IDs. No facts are consulted after BeginCommit.
    // Required RHS GetValue stays at the original occurrence and handler;
    // no remaining syntax refers to a removed binding, including TDZ reads.

    for(const auto& action:*retirement) {
      budget_.Step();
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
      budget_.Step(); const auto* assignment = std::get_if<AssignmentExpr>(&expression.expression);
      if (!assignment) continue;
      const auto* target = std::get_if<SymbolTarget>(&assignment->target);
      // The RHS may be a forwarded copy chain. Affinity comes from the common
      // projected expression model, never from its original local syntax.
      candidate |= target && eligible(target->symbol);
    }
    for(const auto& statement:tree_.statements) {
      budget_.Step();if(const auto* declaration=std::get_if<DeclarationStmt>(&statement.statement))
        candidate |= declaration->initializer && eligible(declaration->symbol);
    }
    if (!candidate) return;
    const auto& flow=CurrentFlow();
    const auto& liveness=CurrentLiveness();
    std::vector<BindingPreference> preferences;
    budget_.Array(preferences,original_preferences_->pairs.size());
    for(std::size_t i=0;i<preferences.size();++i) {
      budget_.Step();const auto pair=original_preferences_->pairs[i];
      preferences[i]={plan_.Storage(pair.first),plan_.Storage(pair.second)};
    }
    auto analyzed = FindBindingInterference(flow,liveness,budget_.Remaining(),preferences);
    if (const auto* error = std::get_if<TreeStructureError>(&analyzed)) throw *error;
    auto facts = std::get<BindingInterference>(std::move(analyzed));
    budget_.Admit(facts.allocated_bytes, 1); budget_.Step(facts.work);
    schedule_.RequireFact(RecoveryFact::kInitializations);
    auto order = AnalyzeFlowInitializationOrder(flow, budget_.Remaining());
    if (const auto* error = std::get_if<TreeStructureError>(&order)) throw *error;
    auto initialization_order = std::get<FlowInitializationOrder>(std::move(order));
    budget_.Admit(initialization_order.allocated_bytes, 1);
    budget_.Step(initialization_order.work);
    budget_.Release(initialization_order.allocated_bytes - initialization_order.RetainedBytes());
    std::vector<StorageBinding> bindings;budget_.Array(bindings,uses_.size());
    for(std::size_t i=0;i<bindings.size();++i) {
      budget_.Step();const SymbolId symbol{static_cast<std::uint32_t>(i)};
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
        const auto node=initialization_order.order.tree.nodes[point->value];
        if(node.begin) {
          bindings[i].initialization_order=node.begin;
          bindings[i].initialized_region=CompletionRegion{node.begin,node.end};
        }
      }
    }
    // Representative choice consumes the same actual locations and completion
    // dominance as the later lifetime/initialization proofs. Aggregate each
    // coordinate domain once; do not walk a graph per slot or mix the domains.
    std::vector<StorageReference> name_references;budget_.Array(name_references,flow.source_shadows.empty()?0:flow.references.size());
    std::size_t located=0;
    std::vector<StorageShadow> shadows;budget_.Array(shadows,flow.source_shadows.size());
    for(std::size_t i=0;i<shadows.size();++i) {
      budget_.Step();const auto& shadow=flow.source_shadows[i];
      shadows[i]={shadow.binding,shadow.region?std::optional{flow.SourceRegions()[shadow.region->value]}:std::nullopt};
    }
    for(const auto& reference:flow.references) {
      budget_.Step();auto& binding=bindings[reference.binding.value];
      const auto completion=initialization_order.order.tree.nodes[reference.point.value].begin;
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
    auto coalesced=PlanStorageCoalescing(facts,bindings,budget_.Remaining(),{shadows,std::span<const StorageReference>{name_references}.first(located)});
    if(const auto* error=std::get_if<TreeStructureError>(&coalesced))throw *error;
    auto delta=std::get<StorageCoalescing>(std::move(coalesced));
    budget_.Admit(delta.allocated_bytes,1);budget_.Step(delta.work);
    auto proposed=std::move(delta.storage);
    bool sharing=false;for(const auto root:proposed){budget_.Step();sharing|=root.has_value();}
    if(!sharing)return;
    // Candidate storage asks additional states of the SAME immutable flow.
    // Query demand is distinct from a plan mutation or manual stale refresh.
    std::vector<LiveBinding> initialization_queries;
    RequireTree(flow.references.size()<=std::numeric_limits<std::size_t>::max()-flow.definitions.size(),TreeStructureError::kResourceLimit);
    const auto occurrences=flow.references.size()+flow.definitions.size();
    RequireTree(occurrences<=std::numeric_limits<std::size_t>::max()-flow.references.size(),TreeStructureError::kResourceLimit);
    budget_.Array(initialization_queries, occurrences + flow.references.size());
    std::size_t queried=0;
    for(const auto& reference:flow.references) {
      budget_.Step();
      if(const auto root=proposed[reference.binding.value]) {
        initialization_queries[queried++]={reference.point,*root};
        initialization_queries[queried++]={reference.point,reference.binding};
      }
    }
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      budget_.Step();const auto& definition=flow.definitions[i];
      if(definition.kind!=FlowDefinitionKind::kUndefined||!liveness.live_definitions[i]||!definition.declaration)continue;
      if(const auto root=proposed[definition.binding.value])initialization_queries[queried++]={definition.point,*root};
    }
    auto candidate_initialized=AnalyzeFlowInitializationQueries(flow,std::span<const LiveBinding>{initialization_queries}.first(queried),
        std::move(initialization_order),budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&candidate_initialized))throw *error;
    const auto& candidate_initialization=std::get<FlowInitializations>(candidate_initialized);
    budget_.Admit(candidate_initialization.allocated_bytes,1);budget_.Step(candidate_initialization.work);
    // Initialization preservation is member-local with fixed representatives.
    // Its owned actions remain valid if name/lifetime closure retains a subset;
    // there is no graph or plan mutation between these independent analyses.
    auto initialized=PlanStorageInitializations(flow,liveness,candidate_initialization,proposed,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&initialized))throw *error;
    const auto& initialization=std::get<StorageInitializations>(initialized);
    budget_.Admit(initialization.allocated_bytes,1);budget_.Step(initialization.work);
    std::vector<SourceRetirement> candidates_mask;
    std::vector<SourceRetirementQuery> references;
    std::vector<SourceRetentionDemand> demands;
    RequireTree(occurrences<=std::numeric_limits<std::size_t>::max()-proposed.size(),TreeStructureError::kResourceLimit);
    budget_.Array(candidates_mask,proposed.size());budget_.Array(references,occurrences);budget_.Array(demands,occurrences+proposed.size());
    std::size_t count=0,demand_count=0;
    for(std::size_t i=0;i<proposed.size();++i) {
      budget_.Step();if(!proposed[i])continue;candidates_mask[i]=SourceRetirement::kProposed;
      if(initialization.blocked[i])demands[demand_count++]={SymbolId{static_cast<std::uint32_t>(i)},{}};
    }
    // All retained reads/writes survive storage sharing, including forwarded
    // RHSs and update halves. Their current semantic owners, not original arena
    // order, define lookup. Storage removal never makes an RHS read conditional.
    for(const auto& reference:flow.references) {
      budget_.Step();const auto root=proposed[reference.binding.value];if(!root)continue;
      RequireTree(reference.owner.has_value(),TreeStructureError::kOwnership);
      references[count++]={{*root,reference.owner},reference.binding,{}};
      // New initialized storage cannot mask an original pre-initialization
      // access. Completion and lexical lifetime stay independent of spelling.
      if(!candidate_initialization.Completed(*root,reference.point)||
          !candidate_initialization.Completed(reference.binding,reference.point)||
          !flow.BindingInScope(*root,reference.owner))demands[demand_count++]={reference.binding,{}};
    }
    // A live undefined initialization becomes a write to the retained slot.
    // Check its actual declaration occurrence in the same final namespace;
    // keeping its old binding removes that proposed write without changing any
    // other member's independently proved initialization action.
    for(const auto& definition:flow.definitions) {
      budget_.Step();const auto binding=definition.binding;const auto root=proposed[binding.value];
      if(definition.kind!=FlowDefinitionKind::kUndefined||!definition.declaration||!root||!initialization.stores[definition.declaration->value])continue;
      const auto statement=*definition.declaration;references[count++]={{*root,statement},binding,{}};
      if(!flow.BindingInScope(*root,statement))demands[demand_count++]={binding,{}};
    }
    references.resize(count);demands.resize(demand_count);
    auto names=AnalyzeSourceNameRetirement(flow,candidates_mask,references,demands,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&names))throw *error;
    auto retirement=std::get<SourceNameRetirement>(std::move(names));
    budget_.Admit(retirement.allocated_bytes,1);budget_.Step(retirement.work);
    // Completion occurrences include recovered declarations, not just original
    // placeholders. Own every remap before commit; shared initialization/liveness
    // decides whether its undefined value needs a successful slot write.
    struct StorageCompletion {StmtId statement;std::optional<SymbolId> write;};
    std::vector<StorageCompletion> completions;
    std::vector<std::optional<ExprId>> retained_values;
    budget_.Array(retained_values,tree_.statements.size());
    // Storage renames definitions which still exist in the current model.
    // A retired initializer may retain only its RHS evaluation; consulting
    // the original declaration here would recreate its already-deleted store.
    for(const auto& definition:flow.definitions) {
      budget_.Step();
      if(definition.declaration&&definition.value)
        retained_values[definition.declaration->value]=definition.value;
    }
    budget_.Array(completions,plan_.declaration_completions.size());std::size_t completion_count=0;
    for(std::size_t i=0;i<plan_.declaration_completions.size();++i) {
      budget_.Step();const auto& completion=plan_.declaration_completions[i];
      if(!completion || completion->kind!=DeclarationCompletionKind::kInitialize ||
          !proposed[completion->binding.value] || retirement.presence[completion->binding.value]==SourceBindingPresence::kRetained)continue;
      completions[completion_count++]={StmtId{static_cast<std::uint32_t>(i)},initialization.stores[i]};
    }
    completions.resize(completion_count);
    for (std::size_t i = 0; i < proposed.size(); ++i) {
      budget_.Step(); if (!proposed[i] || retirement.presence[i]==SourceBindingPresence::kRetained) continue;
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
      budget_.Step();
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
      budget_.Step();const auto id=completions_[at];
      if(!plan_.replacements[id.value]&&!plan_.transports[id.value]&&
          std::holds_alternative<AssignmentExpr>(tree_.expressions[id.value].expression))candidate=true;
    }
    for(const auto& value:plan_.declaration_values){budget_.Step();candidate|=value&&value->target.has_value();}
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
          canonical_order_ ? &*canonical_order_ : nullptr};
      local = AnalyzeRecoveryValueIdentities(tree_, input, budget_);
      bindings = local->bindings;
    }
    const auto replacements = PlanStoredResultElisions(bindings);
    std::vector<StmtId> declaration_values;
    budget_.Array(declaration_values,plan_.declaration_values.size());std::size_t count=0;
    for(std::size_t i=0;i<plan_.declaration_values.size();++i) {
      budget_.Step();const auto& value=plan_.declaration_values[i];
      if(value && value->target && bindings[value->value.value]==plan_.Storage(*value->target))
        declaration_values[count++]={static_cast<std::uint32_t>(i)};
    }
    ApplyStoredResultElisions(replacements);
    for(std::size_t i=0;i<count;++i) {
      budget_.Step();auto value=*plan_.declaration_values[declaration_values[i].value];value.target.reset();
      Edit<RecoveryField::kDeclarationValues>(declaration_values[i],value);
    }
  }
  const ExpressionFacts& AnalyzeExpressions() const {
    schedule_.RequireFact(RecoveryFact::kExpressions);
    return CurrentProjection().expressions;
  }
  void IndexLiteralTexts() {
    // Intern equal UTF-16 values once, independent of projection revisions.
    // Budget character comparisons; never rescan long text at every join.
    budget_.Array(literal_texts_,tree_.texts.size());
    std::vector<TextId> order;budget_.Array(order,tree_.texts.size());
    for(std::size_t i=0;i<order.size();++i){budget_.Step();order[i]={static_cast<std::uint32_t>(i)};}
    const auto compare=[&](TextId left,TextId right) {
      budget_.Step();const auto& a=tree_.texts[left.value];const auto& b=tree_.texts[right.value];
      for(std::size_t i=0;i<std::min(a.size(),b.size());++i) {
        budget_.Step();if(a[i]!=b[i])return a[i]<=>b[i];
      }
      return a.size()<=>b.size();
    };
    std::sort(order.begin(),order.end(),[&](TextId a,TextId b){return compare(a,b)<0;});
    std::optional<TextId> previous;
    for(const auto id:order) {
      budget_.Step();literal_texts_[id.value]=previous&&compare(*previous,id)==0?literal_texts_[previous->value]:id;
      previous=id;
    }
  }
  void IndexPrimitiveValues() {
    budget_.Array(expression_primitives_,tree_.expressions.size());
    std::size_t count=1;  // ECMA-262 empty lexical declaration initializes undefined.
    for(const auto& expression:tree_.expressions){budget_.Step();count+=std::holds_alternative<TreeLiteral>(expression.expression);}
    RequireTree(count<=std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
    budget_.Array(plan_.primitives,count);
    std::uint32_t next=0;undefined_value_={next++};plan_.primitives[undefined_value_.value]=UndefinedLiteral{};
    for(std::size_t i=0;i<tree_.expressions.size();++i) {
      budget_.Step();if(const auto* literal=std::get_if<TreeLiteral>(&tree_.expressions[i].expression)) {
        const PrimitiveId id{next++};expression_primitives_[i]=id;auto value=*literal;
        if(auto* text=std::get_if<TextId>(&value))*text=literal_texts_[text->value];
        plan_.primitives[id.value]=value;
      }
    }
  }
  void IndexValueEquations() {
    // Immutable source instruction meaning, adapted once. Projection below
    // transports committed replacements/storage/value identities; it never
    // re-infers language meaning from a rewritten syntax shape.
    budget_.Array(value_equations_,tree_.expressions.size());
    for(std::size_t i=0;i<tree_.expressions.size();++i) {
      budget_.Step();const auto& node=tree_.expressions[i].expression;auto& equation=value_equations_[i];
      if (const auto* pattern = std::get_if<ArrayPatternExpr>(&node)) {
        has_array_steps_ |= pattern->action == analysis::PatternAction::kStep;
        if (pattern->action == analysis::PatternAction::kCollectRest) {
          const auto capacity = rest_record_reads_.capacity();
          rest_record_reads_.push_back(pattern->operand);
          budget_.Admit(rest_record_reads_.capacity() - capacity, sizeof(ExprId));
        }
      }
      if(std::holds_alternative<TreeLiteral>(node))equation=FlowPrimitiveReference{*expression_primitives_[i]};
      else if(const auto* read=std::get_if<SymbolExpr>(&node))equation=FlowBindingValue{read->symbol};
      else if(const auto* assignment=std::get_if<AssignmentExpr>(&node))equation=FlowExpressionValue{assignment->value};
      else if(const auto* sequence=std::get_if<SequenceExpr>(&node))equation=FlowExpressionValue{sequence->right};
      else if(const auto* choice=std::get_if<ConditionalExpr>(&node))equation=FlowChoiceValue{choice->condition,choice->consequent,choice->alternate};
      else if(const auto* logical=std::get_if<LogicalExpr>(&node))equation=FlowLogicalValue{logical->operation,logical->left,logical->right};
    }
    std::ranges::sort(rest_record_reads_, [&](ExprId a, ExprId b) { budget_.Step(); return a < b; });
  }
  FlowValueEquation ProjectedBindingValue(SymbolId id) const {
    RequireAnalysis();
    if(const auto primitive=plan_.literals[id.value])return FlowPrimitiveReference{*primitive};
    return FlowBindingValue{plan_.ReadBinding(id)};
  }
  const TreeLiteral& LiteralValue(PrimitiveId literal) const {return plan_.primitives[literal.value];}
  bool SameLiteral(PrimitiveId left,PrimitiveId right) const {return SamePrimitiveValue(LiteralValue(left),LiteralValue(right));}
  std::vector<std::optional<ExprId>> PlanStoredResultElisions(
      std::span<const std::optional<SymbolId>> bindings) const {
    std::vector<std::optional<ExprId>> replacements;
    budget_.Array(replacements, tree_.expressions.size());
    for (std::size_t at = 0; at < completion_count_; ++at) {
      budget_.Step(); const auto id = completions_[at];
      if (plan_.replacements[id.value]||plan_.transports[id.value]) continue;
      const auto* assignment = std::get_if<AssignmentExpr>(&tree_.expressions[id.value].expression);
      // The result-binding fact is produced only for writable declarative
      // assignment targets. Missing identity is not evidence of equality.
      if (assignment && bindings[id.value] && bindings[id.value] == bindings[assignment->value.value])
        replacements[id.value] = assignment->value;
    }
    return replacements;
  }
  void ApplyStoredResultElisions(const std::vector<std::optional<ExprId>>& replacements) {
    // A proposed outer elision uses the RHS normal-result identity, which is
    // preserved by every inner elision. Thus the batch does not depend on
    // proposal application order; no newly rewritten syntax is re-matched.
    for (std::size_t i = 0; i < replacements.size(); ++i) {
      budget_.Step();
      if (replacements[i]) {
        Edit<RecoveryField::kReplacements>(ExprId{static_cast<std::uint32_t>(i)},replacements[i]);
      }
    }
  }
  std::vector<StmtId> PlanInertStatements(const FlowStatements& facts) const {
    std::vector<StmtId> omitted;budget_.Array(omitted,tree_.statements.size());std::size_t count=0;
    const auto& flow=CurrentFlow();
    for(const auto id:flow.statement_order) {
      budget_.Step();
      // Grammar retention is distinct from observable computation. All source
      // positions consume the shared role; no AST/root-name exception here.
      if(flow.statement_semantics[id.value]->retention==FlowStatementRetention::kOptional&&facts.observations[id.value].Inert())omitted[count++]=id;
    }
    omitted.resize(count);return omitted;
  }
  bool LegacyConfined(const BindingUses& use, std::optional<StmtId> owner) const {
    if (use.outside_body || !owner || !use.first_container) return false;
    const auto range = containers_[owner->value];
    return *use.first_container >= range.begin && *use.last_container < range.end;
  }
  std::optional<StmtId> ReferenceOwner(const FlowReference& reference) const {
    return reference.owner?statement_owners_[reference.owner->value]:std::nullopt;
  }
  struct BindingExtent {
    std::optional<std::size_t> first,last;
    bool outside=false;
  };
  std::vector<BindingExtent> RetainedExtents() const {
    RequireAnalysis();
    std::vector<BindingExtent> extents;budget_.Array(extents,uses_.size());
    // Signature observations are not modeled by body flow. Keep that explicit
    // gap; absence from the graph is never proof that a signature use vanished.
    for(std::size_t i=0;i<uses_.size();++i) {
      budget_.Step();extents[i].outside=uses_[i].outside_body;
    }
    // Current owners travel with references through replacements and snapshot
    // motion. Source grammar maps those statement owners to lexical destinations.
    // Inspect all retained references, including unreachable printed syntax:
    // control reachability does not excuse a dangling lexical name.
    for(const auto& reference:CurrentFlow().references) {
      budget_.Step();auto& extent=extents[reference.binding.value];
      const auto owner=ReferenceOwner(reference);
      if(!owner){extent.outside=true;continue;}
      const auto position=containers_[owner->value].begin;
      extent.first=extent.first?std::min(*extent.first,position):position;
      extent.last=extent.last?std::max(*extent.last,position):position;
    }
    return extents;
  }
  bool Confined(const BindingExtent& extent,std::optional<StmtId> owner) const {
    if(extent.outside || !owner || !extent.first)return false;
    const auto range=containers_[owner->value];
    return *extent.first>=range.begin && *extent.last<range.end;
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
    std::vector<std::optional<StmtId>> declarations;
    std::vector<std::optional<CoveredWrite>> covered_writes;
    // Retained semantic writes, including projected undefined stores. The
    // original census still locates declaration candidates, not stability.
    std::vector<std::size_t> writes;
    std::span<const FlowReference> references;
  };
  BindingReadCoverage AnalyzeBindingReadCoverage() const {
    const auto& flow=CurrentFlow();
    const auto& expressions=AnalyzeExpressions();
    const auto& live=CurrentLiveness();
    auto analyzed=AnalyzeFlowReadCoverage(flow,live,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    const auto& coverage=std::get<FlowReadCoverage>(analyzed);
    budget_.Admit(coverage.allocated_bytes,1);budget_.Step(coverage.work);
    BindingReadCoverage result;
    budget_.Array(result.declarations,uses_.size());
    budget_.Array(result.covered_writes,uses_.size());
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      budget_.Step();const auto& definition=flow.definitions[i];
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
    budget_.Array(result.writes,uses_.size());
    for(const auto& reference:flow.references) {
      budget_.Step();if(reference.kind==FlowReferenceKind::kWrite)++result.writes[reference.binding.value];
    }
    result.references=flow.references;
    return result;
  }
  FlowValueEquations CurrentValueEquations(ProjectionFacts& facts) const {
    if(!facts.binding_equations) {
      auto& bindings=facts.binding_equations.emplace();
      budget_.Array(bindings,tree_.symbols.size());
      for(std::uint32_t i=0;i<bindings.size();++i) {
        budget_.Step();
        bindings[i]=ProjectedBindingValue({i});
      }
      facts.admitted_bytes+=bindings.capacity()*sizeof(FlowValueEquation);
    }
    return {value_equations_,plan_.replacements,*facts.binding_equations,InitializedReads(),
        plan_.read_literals,{},plan_.transports,plan_.read_sources};
  }
  const FlowConstants& CurrentConstants() const {
    schedule_.RequireFact(RecoveryFact::kConstants);
    auto& facts=CurrentFacts();
    if(!facts.constants) {
      const auto& flow=CurrentFlow();
      const auto expressions=CurrentValueEquations(facts);
      std::vector<FlowDefinitionValue> values;budget_.Array(values,flow.definitions.size());
      for(std::size_t i=0;i<values.size();++i) {
        budget_.Step();const auto& definition=flow.definitions[i];
        switch(definition.kind) {
          case FlowDefinitionKind::kUndefined:case FlowDefinitionKind::kUndefinedStore:
            values[i]=FlowPrimitiveValue{LiteralValue(undefined_value_),undefined_value_};break;
          case FlowDefinitionKind::kAssignment:case FlowDefinitionKind::kInitializer:
            if(definition.value)values[i]=FlowExpressionValue{*definition.value};
            break;
          case FlowDefinitionKind::kIterationCopy:
            if(definition.input)values[i]=*definition.input;
            break;
          // Update computes a new numeric value; its stored-result identity
          // is not a transparent self-copy equation. Entry/external values
          // remain unknown until their independent semantics are modeled.
          case FlowDefinitionKind::kUpdate:case FlowDefinitionKind::kRestParameter:case FlowDefinitionKind::kParameter:
          case FlowDefinitionKind::kCatch:
          case FlowDefinitionKind::kClassInner:
          case FlowDefinitionKind::kFunctionSelf:
            break;
        }
      }
      auto analyzed=AnalyzeFlowConstants(flow,CurrentLiveness(),values,expressions,plan_.primitives,tree_.texts,budget_.Remaining());
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      facts.constants=std::get<FlowConstants>(std::move(analyzed));
      budget_.Admit(facts.constants->allocated_bytes,1);budget_.Step(facts.constants->work);
      facts.admitted_bytes+=facts.constants->allocated_bytes;
    }
    return *facts.constants;
  }
  const FlowCopies& CurrentCopies() const {
    schedule_.RequireFact(RecoveryFact::kCopies);auto& facts=CurrentFacts();
    if(!facts.copies) {
      const auto& flow=CurrentFlow();
      const auto expressions=CurrentValueEquations(facts);
      auto analyzed=AnalyzeFlowCopies(flow,CurrentLiveness(),expressions,budget_.Remaining());
      if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
      facts.copies=std::get<FlowCopies>(std::move(analyzed));
      budget_.Admit(facts.copies->allocated_bytes,1);budget_.Step(facts.copies->work);
      facts.admitted_bytes+=facts.copies->allocated_bytes;
    }
    return *facts.copies;
  }
  bool HasPrivateReads() const {
    const auto& flow=CurrentFlow();
    auto& facts=CurrentFacts();
    if(facts.private_reads) return *facts.private_reads;
    for(const auto& reference:flow.references) {
      budget_.Step();if(reference.kind==FlowReferenceKind::kRead&&
          flow.bindings[reference.binding.value].exposure==FlowBindingExposure::kPrivate) {
        facts.private_reads=true;
        return true;
      }
    }
    facts.private_reads=false;
    return false;
  }
  void Constants() {
    bool candidate=false;
    for(const auto& use:uses_){budget_.Step();candidate|=use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped;}
    if(!candidate||!HasPrivateReads())return;
    const auto& values=CurrentConstants();
    std::vector<std::optional<PrimitiveId>> proposed;budget_.Array(proposed,uses_.size());
    for(std::size_t i=0;i<uses_.size();++i) {
      budget_.Step();const auto& use=uses_[i];
      if(use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&values.values[i])proposed[i]=values.values[i]->literal;
    }
    std::vector<FlowReadConstant> read_proposals;budget_.Array(read_proposals,values.reads.size());std::size_t read_count=0;
    for(const auto& read:values.reads) {
      budget_.Step();const auto* source=std::get_if<FlowBindingValue>(&value_equations_[read.expression.value]);
      RequireTree(source!=nullptr,TreeStructureError::kOwnership);const auto& use=uses_[source->binding.value];
      if(use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&
          (!plan_.read_literals[read.expression.value]||!SameLiteral(*plan_.read_literals[read.expression.value],read.primitive)))
        read_proposals[read_count++]=read;
    }
    // Read substitution only. DeadDefinitions/InitialValues/Bindings decide
    // writes, required evaluations and lexical completion on fresh facts.
    for(std::size_t i=0;i<proposed.size();++i) {
      budget_.Step();if(!proposed[i]||(plan_.literals[i]&&SameLiteral(*plan_.literals[i],*proposed[i])))continue;
      Edit<RecoveryField::kLiterals>(SymbolId{static_cast<std::uint32_t>(i)},proposed[i]);
    }
    for(std::size_t i=0;i<read_count;++i){budget_.Step();const auto& edit=read_proposals[i];Edit<RecoveryField::kReadLiterals>(edit.expression,edit.primitive);}
  }
  void BindingValues() {
    bool candidate=false;
    for(const auto& use:uses_){budget_.Step();candidate|=use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&!use.outside_body;}
    if(!candidate||!HasPrivateReads())return;
    const auto& values=CurrentConstants();
    const auto& copies=CurrentCopies();
    RequireTree(copies.reads.size()<=std::numeric_limits<std::size_t>::max()-values.binding_reads.size(),TreeStructureError::kResourceLimit);
    std::vector<FlowReadBinding> reads;budget_.Array(reads,values.binding_reads.size()+copies.reads.size());
    std::size_t read_count=0;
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
      budget_.Step();const auto* source=std::get_if<FlowBindingValue>(&value_equations_[read.expression.value]);
      RequireTree(source!=nullptr,TreeStructureError::kOwnership);const auto& use=uses_[source->binding.value];
      const auto kind=tree_.symbols[read.binding.value].kind;
      // Copy equality describes values after a successful read. A new
      // enclosing-cell read has no original initialization/completion proof
      // at this occurrence, even when its spelling resolves to the same cell.
      if(kind==BindingKind::kModule||kind==BindingKind::kCapture)continue;
      if(use.private_storage&&!use.RetainsStorage()&&use.declaration&&!use.escaped&&!use.outside_body&&
          !uses_[read.binding.value].generation_storage&&
          plan_.ReadBinding(read.expression,source->binding)!=read.binding)reads[read_count++]=read;
    }
    reads.resize(read_count);
    if(reads.empty())return;
    const auto& flow=CurrentFlow();
    std::vector<std::optional<std::size_t>> occurrence;budget_.Array(occurrence,reads.empty()?0:tree_.expressions.size());
    for(std::size_t i=0;i<reads.size();++i){budget_.Step();occurrence[reads[i].expression.value]=i;}
    std::vector<SourceNameQuery> queries;std::vector<std::size_t> read_owners;
    std::vector<std::uint8_t> read_blocked;
    budget_.Array(queries,flow.references.size());budget_.Array(read_owners,flow.references.size());
    budget_.Array(read_blocked,reads.size());
    std::size_t query_count=0;
    for(const auto& reference:flow.references){
      budget_.Step();if(reference.kind!=FlowReferenceKind::kRead)continue;
      const auto* expression=std::get_if<ExprId>(&reference.site);
      const auto at=expression&&!occurrence.empty()?occurrence[expression->value]:std::nullopt;
      if(!at)continue;
      const auto target=reads[*at].binding;
      if(!reference.owner||!flow.BindingInScope(target,reference.owner)){read_blocked[*at]=1;continue;}
      queries[query_count]={target,reference.owner};read_owners[query_count++]=*at;
    }
    queries.resize(query_count);read_owners.resize(query_count);
    const auto resolved=ResolveNames(flow,queries);
    for(std::size_t i=0;i<query_count;++i){budget_.Step();if(resolved[i]!=SourceNameResolution::kResolved)read_blocked[read_owners[i]]=1;}
    // Commit equality at its actual occurrence. A future storage merge may
    // rename a carrier, but cannot silently retarget these proved reads. The
    // shared current/trial model sees their actual names, units and effects.
    // All-write invariants remain analysis facts, not slot-indexed plan edits.
    for(std::size_t i=0;i<reads.size();++i){budget_.Step();if(!read_blocked[i]){Edit<RecoveryField::kReadSources>(reads[i].expression,reads[i].binding);}}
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
      budget_.Step();const auto& use=uses_[i];
      if(!use.private_storage || use.RetainsStorage() || !use.declaration || use.escaped || plan_.literals[i])continue;
      candidate=true;
    }
    if(!candidate)return;
    const auto& expressions=AnalyzeExpressions();
    // Every earlier commit invalidates these facts. No-op passes can share
    // immutable flow/liveness; coverage and producer identity use one projection.
    const auto coverage=AnalyzeBindingReadCoverage();
    const auto extents=RetainedExtents();
    const auto& flow=CurrentFlow();
    std::vector<std::optional<SymbolId>> roots;
    std::vector<std::uint8_t> discard_rhs;
    budget_.Array(discard_rhs,uses_.size());
    budget_.Array(roots,uses_.size());std::size_t ready=0;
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
      budget_.Step();constant_heads_[i].reset();constant_next_[i].reset();
    }
    for(std::size_t i=0;i<uses_.size();++i) {
      budget_.Step();const auto& use=uses_[i];
      const auto symbol=SymbolId{static_cast<std::uint32_t>(i)};
      if(!coverage.writes[i]&&!use.escaped&&implicit(tree_.symbols[i].kind)) {
        roots[i]=symbol;constant_queue_[ready++]=symbol;continue;
      }
      // Declaration completion is another initialization event, not an opcode
      // or producer shape. Retain its original value/effects/NamedEvaluation;
      // only later private copies disappear. The same observation lifetime
      // prevents stale copies across activation/TDZ/catch/loop boundaries.
      if(!coverage.writes[i]&&!use.escaped&&coverage.declarations[i]&&
          Confined(extents[i],lexical_[coverage.declarations[i]->value])) {
        roots[i]=symbol;constant_queue_[ready++]=symbol;continue;
      }
      if(coverage.writes[i]!=1||use.escaped||!coverage.covered_writes[i]||plan_.literals[i])continue;
      const auto& selected=*coverage.covered_writes[i];
      if(!use.private_storage || use.RetainsStorage() || !use.declaration ||
          (selected.kind==FlowDefinitionKind::kAssignment && selected.effect!=FlowWriteEffect::kInert)) {
        // Keep observable writes and source/cell storage as roots. Coverage
        // permits copying their successful value, not deleting their completion.
        // A deleted constant store cannot provide retained storage.
        roots[i]=symbol;constant_queue_[ready++]=symbol;
        continue;
      }
      const auto rhs=selected.value;
      discard_rhs[i]=expressions.evaluations[rhs.value]==ExpressionEvaluation::kInert;
      // Normal-result identity is shared across sequence, choice and assignment
      // composition. Eliminating storage never authorizes dropping RHS effects.
      if(const auto copy=expressions.bindings[rhs.value];copy && !uses_[copy->value].generation_storage) {
        constant_next_[i]=constant_heads_[copy->value];constant_heads_[copy->value]=symbol;
      } else {roots[i]=symbol;constant_queue_[ready++]=symbol;}
    }
    std::size_t candidates=0;
    for(std::size_t at=0;at<ready;++at) {
      budget_.Step();const auto source=constant_queue_[at];
      for(auto target=constant_heads_[source.value];target;target=constant_next_[target->value]) {
        budget_.Step();RequireTree(!roots[target->value]&&ready<constant_queue_.size(),TreeStructureError::kOwnership);
        roots[target->value]=roots[source.value];constant_queue_[ready++]=*target;++candidates;
      }
    }
    if(!candidates)return;
    std::vector<std::optional<SymbolId>> copy_targets;
    std::vector<SourceRetirement> candidates_mask;
    std::vector<SourceRetirementQuery> references;
    std::vector<SourceRetentionDemand> scope_demands;
    budget_.Array(copy_targets,tree_.statements.size());budget_.Array(candidates_mask,uses_.size());
    budget_.Array(references,coverage.references.size());budget_.Array(scope_demands,coverage.references.size());
    for(std::size_t i=0;i<roots.size();++i) {
      budget_.Step();if(!roots[i]||roots[i]->value==i)continue;
      candidates_mask[i]=SourceRetirement::kProposed;
      // Only inert statement RHS reads vanish with their destination. An
      // embedded/observable RHS remains independently required after retirement.
      const auto statement=coverage.covered_writes[i]->statement;
      if(statement&&discard_rhs[i])copy_targets[statement->value]=SymbolId{static_cast<std::uint32_t>(i)};
    }
    std::size_t count=0,demand_count=0;
    for(const auto& read:coverage.references) {
      budget_.Step();if(read.kind!=FlowReferenceKind::kRead)continue;
      if(!roots[read.binding.value]||roots[read.binding.value]==read.binding)continue;
      RequireTree(read.owner.has_value(),TreeStructureError::kOwnership);
      const auto discarded=flow.events[read.point.value].discarded;
      const auto target=discarded?copy_targets[flow.discarded[discarded->value].statement.value]:std::nullopt;
      references[count++]={{*roots[read.binding.value],read.owner},read.binding,target};
      // Lexical containment remains independent of name resolution and TDZ.
      if(!flow.BindingInScope(*roots[read.binding.value],read.owner))scope_demands[demand_count++]={read.binding,target};
    }
    references.resize(count);scope_demands.resize(demand_count);
    auto analyzed=AnalyzeSourceNameRetirement(flow,candidates_mask,references,scope_demands,budget_.Remaining());
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    auto retirement=std::get<SourceNameRetirement>(std::move(analyzed));
    budget_.Admit(retirement.allocated_bytes,1);budget_.Step(retirement.work);
    // An owned delta survives invalidation. No shared fact is consulted after
    // BeginCommit; value/effect eligibility and common name closure are complete.
    for(std::size_t i=0;i<roots.size();++i) {
      budget_.Step();if(!roots[i]||roots[i]->value==i||retirement.presence[i]==SourceBindingPresence::kRetained)continue;
      const auto& selected=*coverage.covered_writes[i];const auto& use=uses_[i];
      Edit<RecoveryField::kAliases>(SymbolId{static_cast<std::uint32_t>(i)},roots[i]);
      RemoveCoveredWrite(selected,*use.declaration);
      if(const auto& site=declaration_sites_[i])Edit<RecoveryField::kDeclarations>(site->statement,std::nullopt);
      if(selected.statement && discard_rhs[i]) {
        Edit<RecoveryField::kOmissions>(*selected.statement,1);Edit<RecoveryField::kDeclarations>(*selected.statement,std::nullopt);
      }
    }
  }
  void PublishScopeUses(const RecoveryFlow& flow) {
    budget_.Array(plan_.scope_uses,tree_.symbols.size());
    // Container intervals intentionally omit ordinary statements; use a full
    // semantic statement order for destination partitioning, never arena IDs.
    std::vector<std::size_t> order;std::vector<StmtId> pending;
    budget_.Array(order,tree_.statements.size());budget_.Array(pending,tree_.statements.size());
    std::size_t count=1,ordinal=0;pending[0]=tree_.body;
    while(count) {
      budget_.Step();const auto id=pending[--count];order[id.value]=ordinal++;
      const auto start=count;
      StatementChildren(tree_,id,[&](StmtId child){budget_.Step();pending[count++]=child;});
      std::reverse(pending.begin()+start,pending.begin()+count);
    }
    for(const auto& definition:flow.definitions) {
      budget_.Step();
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
    for (const auto& reference : flow.references) {
      budget_.Step();
      auto& use = plan_.scope_uses[reference.binding.value];
      if (reference.kind == FlowReferenceKind::kWrite && use.declaration &&
          reference.site == FlowReferenceSite{*use.declaration}) continue;
      if (has_array_steps_ && use.private_temporary && use.references < BindingScopeUse::kReferenceSaturation)
        ++use.references;
      if (reference.kind == FlowReferenceKind::kWrite) {
        using Writes = BindingScopeUse::Writes;
        use.writes = use.writes == Writes::kNone ? Writes::kOne : Writes::kMultiple;
      }
      observe(use, reference.owner);
    }
    plan_.capture_uses_complete = cells_.captures_complete;
    plan_.rest_capture_uses_complete = !rest_record_reads_.empty() && plan_.capture_uses_complete;
    if (tree_.script_scope || !cells_.captures.empty()) {
      // A caller can observe a cell as soon as its closure is created.
      for (const auto& capture : cells_.captures) {
        budget_.Step();
        const auto binding = plan_.Storage(capture.binding);
        auto& use = plan_.scope_uses[binding.value];
        const auto owner = capture.creation.value < flow.expression_owners.size()
            ? flow.expression_owners[capture.creation.value] : std::nullopt;
        if (!owner || !use.first || order[owner->value] <= order[use.first->value])
          use.capture_at_or_before_first_use = true;
        if (tree_.script_scope && tree_.symbols[binding.value].scope == tree_.body_scope)
          observe(use, owner);
      }
      if (tree_.script_scope && !cells_.captures_complete) for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
        budget_.Step();
        if (tree_.symbols[i].scope == tree_.body_scope) plan_.scope_uses[i].unlocated = true;
      }
    }
    // Only statement projections that coalesce writes need a storage proof.
    // The flow has already verified removal of the original declaration and
    // its uses. Snapshot transports to a different live binding keep it live.
    for (const auto assignment : nullish_.statement_assignments) {
      budget_.Step();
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
    std::vector<std::optional<Save>> saves;
    for (std::size_t i = 0; i < nullish_.projections.size(); ++i) {
      budget_.Step();
      if (!nullish_.projections[i]) continue;
      const ExprId guard{static_cast<std::uint32_t>(i)};
      const auto store = nullish_.Base(tree_, guard);
      if (!plan_.normal_stores[store.value] || nullish_.Omission(guard) || nullish_.Omission(store)) continue;
      const auto owner = flow.expression_owners[guard.value];
      if (!owner || owner != flow.expression_owners[store.value]) continue;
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
      if (saves.empty()) budget_.Array(saves, tree_.symbols.size());
      auto& save = saves[binding];
      if (save) save->retained = true;
      else save = Save{guard, store, assignment->value, *owner, *scope.declaration};
    }
    if (saves.empty()) return;
    // The flow deliberately keeps the original null/undefined control and
    // its reads. Only the selected guard may remove those name observations.
    // The completed RHS stays at its original occurrence and lexical scope.
    for (std::size_t i = 0; i < tree_.symbols.size(); ++i) {
      budget_.Step();
      const SymbolId binding{static_cast<std::uint32_t>(i)};
      const auto storage = plan_.Storage(binding);
      if (storage != binding && saves[storage.value]) saves[storage.value]->retained = true;
    }
    for (const auto& reference : flow.references) {
      budget_.Step();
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
      budget_.Step();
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
      budget_.Step();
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
    if (tree_.home_object != HomeObjectBinding::kNone) for (const auto& node : tree_.expressions) {
      budget_.Step();
      if (const auto* assignment = std::get_if<AssignmentExpr>(&node.expression);
          assignment && assignment->lookup == analysis::PropertyLookup::kSuper)
        RequireTree(plan_.evaluations[assignment->value.value] == ExpressionEvaluation::kInert,
            TreeStructureError::kOwnership);
    }
    for (std::size_t i = 0; i < tree_.children.size(); ++i) {
      budget_.Step(); plan_.child_counts[i + 1] = plan_.child_counts[i] + !plan_.omitted[tree_.children[i].value];
    }
    cost_.witnesses=progress_?progress_->Witnesses():0;plan_.cost=cost_;
    plan_.allocated_bytes = budget_.Bytes(); plan_.work = budget_.Work(); return std::move(plan_);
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
      budget_.Step(); const auto visit = expressions_[--pending];
      const auto& node = tree_.expressions[visit.expression.value].expression;
      if (!visit.finish) {
        expression_owners_[visit.expression.value]=projector?projector:container;
        expression_projections_[visit.expression.value]=projector.has_value();
        expressions_[pending++] = {visit.expression, true, visit.field_receiver};
        const auto first_child=pending;
        const auto* field = std::get_if<FieldDefinitionExpr>(&node);
        has_field_definitions_ |= field != nullptr;
        VisitExpressionChildren(tree_, node, [&](ExprId child) {
          budget_.Step(); RequireTree(pending < expressions_.size(), TreeStructureError::kOwnership);
          expressions_[pending++] = {child, false, visit.field_receiver || (field && child == field->receiver)};
        });
        // VisitExpressionChildren owns source evaluation order. A LIFO worklist
        // must reverse its pushed children, never evaluate arguments backwards.
        // Shared flow owns branch/activation and initialization facts. Here
        // RHS completion still precedes the original identifier PutValue.
        std::reverse(expressions_.begin()+first_child,expressions_.begin()+pending);
        if (const auto* read = std::get_if<SymbolExpr>(&node)) Observe(read->symbol, visit.expression, container, projector);
        for(const auto& capture:cells_.Captured(visit.expression,budget_))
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
  const FunctionTree& tree_;
  const LoopSyntax& loops_;
  const NullishSyntax& nullish_;
  TreeCheckBudget& budget_;
  const OriginalFlow* original_;
  const GeneratorInvocationSyntax* invocation_;
  BindingInitializers plan_;
  std::vector<BindingUses> uses_;
  std::vector<std::optional<StmtId>> original_declarations_;
  std::vector<std::optional<DeclarationSite>> declaration_sites_;
  std::vector<std::optional<StmtId>> declaration_containers_;
  std::vector<std::uint8_t> projected_;
  std::vector<ContainerRange> containers_;
  std::vector<std::optional<StmtId>> container_parents_;
  std::vector<StmtId> container_order_;
  std::vector<std::optional<StmtId>> lexical_, projectors_;
  std::vector<std::optional<StmtId>> retained_bodies_;
  std::vector<ProjectionObservation> projection_observations_;
  std::size_t projection_count_ = 0;
  std::size_t next_container_ = 0;
  std::vector<ExpressionVisit> expressions_;
  std::vector<ExprId> completions_;
  std::size_t completion_count_ = 0;
  std::vector<std::optional<StmtId>> statement_owners_;
  std::shared_ptr<const SourceScopeLayout> source_layout_;
  std::vector<SourceBindingShadow> source_shadows_;
  std::vector<std::uint8_t> unique_spellings_;
  std::vector<std::optional<SourceRegionId>> source_scope_regions_;
  std::vector<SourceAllocation> source_allocations_;
  std::vector<LoopEntryOccurrence> loop_entry_occurrences_;
  std::vector<ScopeId> canonical_scopes_;
  std::vector<TextId> literal_texts_;
  std::vector<std::optional<PrimitiveId>> expression_primitives_;
  PrimitiveId undefined_value_;
  std::vector<FlowValueEquation> value_equations_;
  std::vector<ExprId> rest_record_reads_;
  SourceCells cells_;
  std::optional<RecoveryFlowInputs> checked_inputs_;
  std::optional<CanonicalRecoveryOrder> canonical_order_;
  std::vector<SourceBindingScope> original_binding_scopes_;
  std::vector<std::uint8_t> private_bindings_;
  bool has_private_bindings_ = false;
  bool has_field_definitions_ = false;
  bool has_array_steps_ = false;
  std::vector<std::uint8_t> stable_entries_;
  bool mapped_arguments_=false;
  std::vector<std::optional<StmtId>> expression_owners_;
  std::vector<std::uint8_t> expression_projections_;
  std::vector<std::optional<SymbolId>> constant_heads_, constant_next_;
  std::vector<SymbolId> constant_queue_;
  std::vector<StatementVisit> statements_;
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
    const FunctionTree& tree, const LoopSyntax& loops, const NullishSyntax& nullish,
    analysis::SemanticBudget budget, const OriginalFlow* original, const GeneratorInvocationSyntax* invocation) {
  try {
    TreeCheckBudget checked(budget); return Initializers(tree, loops, nullish, checked, original, invocation).Run();
  } catch (TreeStructureError error) { return error;
  } catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit;
  } catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
}
