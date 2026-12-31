// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "../analysis/value_edits.h"
#include "expression_children.h"
#include "expression_grammar.h"
#include "predicate_facts.h"
#include "function_tree.h"
#include "admitted_tree_environments.h"
#include "native_arguments.h"
#include "class_inner_scope.h"
#include "switch_region.h"
#include "forward_control.h"
#include "forward_prefix.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/source/global_reference.h"
#include "abcd/source/scalar_expression.h"
#include "capture_aliases.h"
#include "carried_declarations.h"
#include "carried_lifetimes.h"
#include "carried_slot.h"
#include "cell_lifetime.h"
#include "checked_read_event.h"
#include "completion_tree.h"
#include "evaluation_disposition.h"
#include "literal_field_forest.h"
#include "exception_tree.h"
#include "family_file.h"
#include "for_in_emission.h"
#include "for_in_evaluation.h"
#include "for_of_emission.h"
#include "for_of_evaluation.h"
#include "phase_corridor.h"
#include "recovery_flow.h"
#include "recovery_scratch.h"
#include "tree_labels.h"
#include "tree_semantics.h"
#include "tree_structure.h"

namespace abcd::source {
class FunctionTreeEvaluationCheck {
 public:
  static std::variant<std::uint64_t, EvaluationFailure> Verify(const analysis::ValueProgram& graph,
      const EvaluationPlan& plan, ForOfEvaluationInput& input) {
    input.tree_graph_ = nullptr;
    input.tree_evaluation_ = nullptr;
    input.tree_iteration_ = nullptr;
    auto checked = VerifyPhasedEvaluationPlan(graph, plan, &input);
    if (std::holds_alternative<std::uint64_t>(checked)) {
      // The plan and its original graph stay immutable during expression and
      // statement assembly. Consumers still prove their own placements.
      input.tree_graph_ = &graph;
      input.tree_evaluation_ = &plan;
      input.tree_iteration_ = plan.for_of.get();
      input.tree_revision_ = graph.revision;
      input.tree_cfg_revision_ = graph.cfg_revision;
    }
    return checked;
  }
};
namespace {
using Error = FunctionTreeError;
struct ChildLink { StmtId statement; std::optional<std::size_t> next; };
struct BlockDraft {
  StmtId statement;
  ScopeId scope;
  ScopeId activation;
  std::optional<std::size_t> first;
  std::optional<std::size_t> last;
  std::uint32_t count = 0;
};
struct RegionTask {
  ControlId control;
  std::size_t draft;
  std::optional<ControlId> stop = std::nullopt;
};
constexpr ScopeId kParameterScope{0};
constexpr ScopeId kBodyScope{1};
constexpr ScopeId kCaptureScope{2};
constexpr std::size_t kFunctionScopes = 2;

enum class TreeBuildPurpose : std::uint8_t {
  kFunction,
  kForOfDraft,
  kClassInitializerDraft
};
}  // namespace

class TreeBuilder {
 public:
  TreeBuilder(const analysis::ValueProgram& graph, const ControlPlan& control,
              const EvaluationPlan& evaluation, FunctionSyntax syntax,
              ExpressionConstants constants,
              const IncomingCaptureTree* incoming,
              const ExceptionTreeInput* exceptions = nullptr,
              RecoveryMode recovery = RecoveryMode::kCompleteOnly,
              TreeBuildPurpose purpose = TreeBuildPurpose::kFunction,
              const ClassInitializerTreeInput* class_input = nullptr,
              const analysis::ValueEnvironments* admitted_environments = nullptr,
              InitialIterationCheck iteration_check = InitialIterationCheck::kInDraft)
      : graph_(graph),
        control_(control),
        evaluation_(evaluation),
        syntax_(std::move(syntax)),
        initial_names_(syntax_.names.size()), initial_texts_(syntax_.texts.size()),
        initial_captures_(syntax_.captures.size()),
        constants_(constants),
        purpose_(purpose),
        incoming_(incoming),
        exceptions_(exceptions),
        recovery_(recovery),
        class_input_(class_input), admitted_environments_(admitted_environments),
        iteration_check_(iteration_check) {}

  FunctionSyntax ReleaseFailedSyntax() {
    if (!tree_.names.empty()) syntax_.names = std::move(tree_.names);
    if (!tree_.texts.empty()) syntax_.texts = std::move(tree_.texts);
    syntax_.names.resize(initial_names_); syntax_.texts.resize(initial_texts_);
    syntax_.captures.resize(initial_captures_);
    if (tree_.concurrent) syntax_.concurrent = std::move(tree_.concurrent);
    return std::move(syntax_);
  }
  ExceptionFunctionDraft Build() {
    const ScopedExceptionLayout catch_layout(graph_, exceptions_ ? &exceptions_->regions.layout : nullptr);
    std::optional<ScopedExceptionControlCheck> control_check;
    if (exceptions_) control_check.emplace(exceptions_->body, graph_, exceptions_->input,
        exceptions_->regions, exceptions_->control, exceptions_->for_of ? &exceptions_->for_of->ownership : nullptr);
    if (class_input_) {
      Require(purpose_ == TreeBuildPurpose::kClassInitializerDraft &&
                  !incoming_ && syntax_.captures.empty() &&
                  class_input_->name.value < syntax_.names.size(),
              Error::kCapture);
      for (const auto& r : class_input_->scope.requirements) {
        if (r.owner.family == class_input_->family &&
            r.owner.member == class_input_->member &&
            r.kind == ClassSelfRequirementKind::kOuter)
          class_outer_ = true;
      }
    }
    if(evaluation_.for_of) {
      const auto acquisition=evaluation_.for_of->identity.loops.front().acquisition;
      WitnessScope witness(*this,TreeObligation::kForOfCorrespondence,At(acquisition));
      Require(exceptions_ && exceptions_->for_of,Error::kControl);
      checked_exceptions_.emplace(*exceptions_);
      const auto checked = FunctionTreeEvaluationCheck::Verify(graph_, evaluation_, *checked_exceptions_->for_of);
      if(const auto* error=std::get_if<EvaluationFailure>(&checked)) {
        if(error->kind==EvaluationError::kResourceLimit)throw Error::kResourceLimit;
        if(error->kind==EvaluationError::kWorkLimit)throw Error::kWorkLimit;
        Fail(Error::kSemantics,*error,TreeObligation::kForOfCorrespondence);
      }
      exceptions_ = &*checked_exceptions_;
      auto view=BuildForOfEmissionView(graph_,*exceptions_->for_of,*evaluation_.for_of,&evaluation_);
      if(const auto* f=std::get_if<ForOfIterationFailure>(&view)) {
        if(f->kind==ForOfIterationError::kResourceLimit)throw Error::kResourceLimit;
        if(f->kind==ForOfIterationError::kWorkLimit)throw Error::kWorkLimit;
        Fail(Error::kControl,ForOfEvaluationFailure(graph_,*f,evaluation_.for_of->completion_ports.get()),TreeObligation::kForOfCorrespondence);
      }
      iteration_=std::get<ForOfEmissionView>(std::move(view));
    }
    if (evaluation_.for_in) {
      const auto checked = exceptions_ ? VerifyPhasedEvaluationPlan(graph_, evaluation_,
          exceptions_->for_of ? &*exceptions_->for_of : nullptr) :
          VerifyEvaluationPlan(graph_, evaluation_);
      if (const auto* error = std::get_if<EvaluationFailure>(&checked)) {
        if (error->kind == EvaluationError::kResourceLimit) throw Error::kResourceLimit;
        if (error->kind == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
        Fail(Error::kSemantics, *error, TreeObligation::kForInCorrespondence);
      }
      Require(exceptions_, Error::kControl);
      auto projected = BuildForInEmissionView(graph_, exceptions_->regions, exceptions_->control,
          *evaluation_.for_in, *evaluation_.for_in_events,
          iteration_ ? &iteration_->forwarding : nullptr, &evaluation_);
      if (const auto* error = std::get_if<ForInFailure>(&projected)) {
        if (error->kind == ForInError::kResourceLimit) throw Error::kResourceLimit;
        if (error->kind == ForInError::kWorkLimit) throw Error::kWorkLimit;
        WitnessScope witness(*this, TreeObligation::kForInCorrespondence,
            At(error->operation.value_or(error->acquisition.value_or(evaluation_.for_in->loops.front().acquisition))));
        Fail(Error::kControl, ForInEvaluationFailure(graph_, *error), TreeObligation::kForInCorrespondence);
      }
      enumeration_ = std::get<ForInEmissionView>(std::move(projected));
      const auto copies = VerifyForInCopyState(graph_, evaluation_, *enumeration_);
      if (const auto* error = std::get_if<ForInFailure>(&copies)) {
        if (error->kind == ForInError::kResourceLimit) throw Error::kResourceLimit;
        if (error->kind == ForInError::kWorkLimit) throw Error::kWorkLimit;
        WitnessScope witness(*this, TreeObligation::kForInCorrespondence,
            At(error->operation.value_or(error->acquisition.value_or(evaluation_.for_in->loops.front().acquisition))));
        Fail(Error::kControl, ForInEvaluationFailure(graph_, *error), TreeObligation::kForInCorrespondence);
      }
    }
    if (exceptions_ && evaluation_.cells) CheckCellLifetimes();
    Require(syntax_.parameters.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    Require(constants_.name_count == syntax_.names.size() &&
            constants_.text_count == syntax_.texts.size(), Error::kName);
    if (constants_.number_type_text) {
      Require(constants_.number_type_text->value < syntax_.texts.size() &&
              syntax_.texts[constants_.number_type_text->value] == u"number", Error::kName);
    }
    // The directive moves into the tree with its request and async evidence.
    CaptureNames();
    if (exceptions_) {
      const auto checked = VerifyExceptionControl(exceptions_->body, graph_, exceptions_->input,
          exceptions_->regions, exceptions_->control, exceptions_->for_of?&exceptions_->for_of->ownership:nullptr);
      if (const auto* error = std::get_if<ExceptionControlError>(&checked)) {
        if (*error == ExceptionControlError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ExceptionControlError::kWorkLimit) throw Error::kWorkLimit;
        Fail(Error::kControl, *error, TreeObligation::kControlVerification);
      }
    } else {
      const auto control = VerifyControlPlan(graph_, control_);
      if (const auto* error = std::get_if<ControlError>(&control)) {
        if (*error == ControlError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ControlError::kWorkLimit) throw Error::kWorkLimit;
        Fail(Error::kControl, *error, TreeObligation::kControlVerification);
      }
    }
    if (evaluation_.phis) {
      try {
        logicals_ = FindSelectionExpressions(graph_, control_, evaluation_, exceptions_);
        if (!logicals_.empty()) {
          logical_branches_.resize(graph_.ops.size());
          Grow(selection_paths_, control_.nodes.size());
          original_prefixes_.resize(graph_.ops.size());
          for (std::size_t i = 0; i < logicals_.size(); ++i) {
            logical_branches_[logicals_[i].branch.value] = i;
            if (logicals_[i].original_prefix) for (const auto prefix : *logicals_[i].original_prefix) {
              Require(!original_prefixes_[prefix.value], Error::kOwnership); original_prefixes_[prefix.value] = 1;
            }
            for (const auto& prefix : logicals_[i].original_condition_prefixes) {
              Require(!original_prefixes_[prefix.operation.value], Error::kOwnership); original_prefixes_[prefix.operation.value] = 1;
            }
            for (const auto effect : logicals_[i].arm_effects) {
              Require(!original_prefixes_[effect.value], Error::kOwnership); original_prefixes_[effect.value] = 1;
            }
          }
        }
        if (iteration_) iteration_->BindSelectionGuards(graph_, evaluation_, logicals_);
      } catch (EvaluationError error) {
        // Phase corridors use the evaluation quota inside the selection proof.
        if (error == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
        if (error == EvaluationError::kResourceLimit) throw Error::kResourceLimit;
        Fail(Error::kSemantics, EvaluationFailure{error}, TreeObligation::kSemantics);
      } catch (TreeStructureError error) {
        if (error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
        if (error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
        Fail(Error::kStructure, error, TreeObligation::kExpressionOwnership);
      }

    }
    OrientBranches();
    std::pmr::vector<ModuleSymbol> modules{&assembly_};
    Grow(modules, syntax_.modules.size());
    for (const auto& alias : syntax_.modules) { modules.push_back(alias.target); }
    const auto build_forest = exceptions_ ? BuildPhasedExpressionForest : BuildExpressionForest;
    std::variant<ExpressionForest, ExpressionFailure> expressions;
    if (exceptions_ && exceptions_->result_stages) {
      auto staged = BuildResultStagedExpressionForest(graph_, evaluation_, exceptions_->result_stages->stages, exceptions_->result_stages->entry,
        static_cast<std::uint32_t>(syntax_.parameters.size()), syntax_.owner,
        constants_, modules,
        (incoming_ && !incoming_->cells.targets.empty()) || exceptions_ || !syntax_.captures.empty()
            ? RecoveryMode::kCompleteOnly : recovery_, syntax_.names, logicals_, branch_polarity_, syntax_.callable, kSourceArithmetic, syntax_.parameter_form, enumeration_ ? &*enumeration_ : nullptr, exceptions_ && exceptions_->for_of?&*exceptions_->for_of:nullptr, iteration_?&*iteration_:nullptr);
      if (const auto* failure = std::get_if<ExpressionFailure>(&staged)) expressions = *failure;
      else expressions = std::move(std::get<ResultStagedExpressionForest>(staged).forest);
    } else {
      expressions = build_forest(graph_, evaluation_,
        static_cast<std::uint32_t>(syntax_.parameters.size()), syntax_.owner,
        constants_, modules,
        (incoming_ && !incoming_->cells.targets.empty()) || exceptions_ || !syntax_.captures.empty()
            ? RecoveryMode::kCompleteOnly : recovery_, syntax_.names, logicals_, branch_polarity_, syntax_.callable, kSourceArithmetic, syntax_.parameter_form, enumeration_ ? &*enumeration_ : nullptr, exceptions_ && exceptions_->for_of?&*exceptions_->for_of:nullptr, iteration_?&*iteration_:nullptr);
    }
    if (const auto* error = std::get_if<ExpressionFailure>(&expressions)) {
      if (*error == ExpressionError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == ExpressionError::kWorkLimit) throw Error::kWorkLimit;
      auto failure = FunctionTreeFailure{Error::kExpression, *error, syntax_.method};
      if (const auto* placement = std::get_if<ClassKeyPlacementFailure>(&error->cause))
        failure.tree = TreeFailureEvidence{TreeObligation::kExpressionOwnership, At(placement->operation)};
      throw failure;
    }
    forest_ = std::get<ExpressionForest>(std::move(expressions));
    ReleaseStorage(modules);
    if (graph_.arguments && NativeArguments(syntax_.identity.contract) && syntax_.strictness == Strictness::kStrict) {
      const auto result = ProveNativeArguments(graph_, syntax_.callable, evaluation_.cells ? &evaluation_.cells->cells : nullptr,
          syntax_.identity.contract);
      if (const auto* proof = std::get_if<NativeArgumentsProof>(&result)) {
        if (const auto expression = forest_.operations[proof->snapshot.value]) {
          auto* snapshot = std::get_if<ArgumentSnapshotExpr>(&forest_.expressions[expression->value].expression);
          Require(snapshot, Error::kOwnership);
          snapshot->form = ArgumentSnapshotForm::kNativeEntry;
        }
      }

    }
    tree_.identity = syntax_.identity;
    tree_.method = syntax_.method;
    tree_.owner = syntax_.owner;
    tree_.sendable = syntax_.sendable;
    tree_.module_domain = syntax_.module_domain;
    tree_.concurrent = std::move(syntax_.concurrent); tree_.callable = syntax_.callable;
    if (exceptions_) {
      tree_.generator_invocation_end = exceptions_->generator_invocation_end;
      tree_.ark_async_generator_return = exceptions_->ark_async_generator_return;
      tree_.approximate_async_prelude = exceptions_->approximate_async_prelude;
      tree_.repeated_receiver_frame = exceptions_->repeated_receiver_frame;
      tree_.approximate_rest_close = exceptions_->approximate_rest_close;
      tree_.approximate_resume = exceptions_->approximate_resume;
      tree_.assumed_parent_reads.assign(exceptions_->assumed_parent_reads.begin(), exceptions_->assumed_parent_reads.end());
    }
    Require(evaluation_.derived_protocol.has_value() ==
                (constants_.derived_protocol != nullptr),
            Error::kOwnership);
    if (constants_.derived_protocol) {
      Require(*evaluation_.derived_protocol == *constants_.derived_protocol,
              Error::kOwnership);
      tree_.derived_protocol.emplace();
      const auto copy = [&](auto& to, const auto& from) {
        using T = typename std::decay_t<decltype(to)>::value_type;
        to.assign(from.begin(), from.end());
      };
      copy(tree_.derived_protocol->calls, constants_.derived_protocol->calls);
      copy(tree_.derived_protocol->returns,
           constants_.derived_protocol->returns);
      copy(tree_.derived_protocol->reads, constants_.derived_protocol->reads);
      copy(tree_.derived_protocol->bindings,
           constants_.derived_protocol->bindings);
      copy(tree_.derived_protocol->implicit_returns,
           constants_.derived_protocol->implicit_returns);
    }
    tree_.home_object = syntax_.home_object;
    tree_.parameter_form = syntax_.parameter_form;
    tree_.constructor_form = constants_.implicit_constructor ? ConstructorForm::kImplicit : ConstructorForm::kExplicit;
    if (!constants_.receiver_guards.empty()) {
      if (exceptions_ && tree_.callable == CallableKind::kDerivedConstructor)
        Require(constants_.phased_derived, Error::kOwnership);
      tree_.receiver_guards.assign(constants_.receiver_guards.begin(), constants_.receiver_guards.end());
      for (std::size_t i = 0; i < tree_.receiver_guards.size(); ++i) {
        const auto id = tree_.receiver_guards[i];
        Require((i == 0 || tree_.receiver_guards[i - 1] < id) && id.value < graph_.ops.size() &&
            analysis::IsValueOperation<analysis::ValueSuperCheck>(graph_.ops[id.value].operation), Error::kOwnership);
        // A non-constructor may consume only a proven initialized captured
        // receiver. Repeated-super/uninitialized checks remain constructor-only.
        Require(tree_.callable == CallableKind::kDerivedConstructor ||
            std::get<analysis::ValueSuperCheck>(graph_.ops[id.value].operation).kind ==
                analysis::SuperCheckKind::kRequireInitialized, Error::kOwnership);
      }
    }
    tree_.script_record = syntax_.script_record;
    tree_.strictness = syntax_.strictness;
    tree_.inferred_name = syntax_.inferred_name;
    tree_.value_revision = graph_.revision;
    tree_.cfg_revision = graph_.cfg_revision;
    tree_.names = std::move(syntax_.names);
    tree_.texts = std::move(syntax_.texts);
    tree_.expressions = std::move(forest_.expressions);
    if (IsArrowCallable(tree_.callable)) {
      for (const auto& node : tree_.expressions) {
        // DEFINEFUNC can tag a nonconstructible callable as an arrow even
        // when it reads its own invocation receiver. A strict concise method
        // carries that receiver. Never rebind a lexical this or home object.
        const bool dynamic_receiver = std::holds_alternative<ThisExpr>(node.expression) &&
            constants_.lexical_receiver_checks.empty() && tree_.strictness == Strictness::kStrict &&
            tree_.inferred_name;
        if (dynamic_receiver) {
          tree_.invocation = InvocationForm::kReceiverMethod;
          break;
        }
        if (std::holds_alternative<ArgumentSnapshotExpr>(node.expression))
          tree_.invocation = InvocationForm::kArrowMethod;
      }
    }
    tree_.properties = std::move(forest_.properties);
    tree_.arguments = std::move(forest_.arguments);
    tree_.closure_captures = std::move(forest_.closure_captures);
    tree_.origins = std::move(forest_.origins);
    tree_.origin_parts = std::move(forest_.origin_parts);
    Reserve();
    if (enumeration_) {
      const auto count = enumeration_->loops.size();
      Grow(enumeration_drafts_, count); enumeration_drafts_.resize(count);
      Grow(enumeration_parents_, count); enumeration_parents_.resize(count);
      Grow(enumeration_exhaustion_drafts_, count); enumeration_exhaustion_drafts_.resize(count);
      Grow(enumeration_statements_, count); enumeration_statements_.resize(count);
    }
    if(iteration_) {
      Grow(iteration_drafts_,iteration_->loops.size());iteration_drafts_.resize(iteration_->loops.size());
      Grow(iteration_parents_,iteration_->loops.size());iteration_parents_.resize(iteration_->loops.size());
      Grow(exhaustion_drafts_,iteration_->loops.size());exhaustion_drafts_.resize(iteration_->loops.size());
      Grow(break_drafts_,iteration_->exit_copies.routes.size());break_drafts_.resize(iteration_->exit_copies.routes.size());
      if(iteration_->single_pass){Grow(single_pass_statements_,iteration_->loops.size());single_pass_statements_.resize(iteration_->loops.size());}
      Grow(iteration_recorded_,graph_.ops.size());iteration_recorded_.resize(graph_.ops.size());
    }
    if(control_.switches) {
      Grow(switch_entries_,graph_.blocks.size());switch_entries_.resize(graph_.blocks.size());
      Grow(switch_tests_,graph_.blocks.size());switch_tests_.resize(graph_.blocks.size());
      Grow(switch_statements_,control_.switches->regions.size()+control_.switches->wrapper_count);switch_statements_.resize(control_.switches->regions.size()+control_.switches->wrapper_count);
      for(std::uint32_t r=0;r<control_.switches->regions.size();++r){switch_entries_[control_.switches->regions[r].entry.value]=r;}
      for(std::uint32_t c=0;c<control_.switches->clauses.size();++c){if(control_.switches->clauses[c].test)switch_tests_[control_.switches->clauses[c].test->block.value]=c;}
    }
    if(control_.forward_regions) {
      Grow(regions_,control_.forward_regions->regions.size());regions_.resize(control_.forward_regions->regions.size());
      Grow(forward_prefixes_,graph_.blocks.size());forward_prefixes_.resize(graph_.blocks.size());
    }
    ReservedNames();
    Bindings();
    CarryBindings();
    EmbedExpressionStages();
    RewriteCarriedAccesses();
    Require(control_.entry.value < control_.nodes.size(), Error::kControl);
    // Start with the known control and declaration inventory. Synthetic
    // statements still grow through the checked insertion path.
    Grow(tree_.statements, std::max(control_.nodes.size(), tree_.symbols.size()));
    const auto root_origin = BodyOrigin();
    const auto root = Block(kBodyScope, root_origin);
    tree_.body = drafts_[root].statement;
    for (std::size_t i = forest_.bindings.SourceParameterCount(); i < tree_.symbols.size(); ++i) {
      if (tree_.symbols[i].kind == BindingKind::kLocal ||
          tree_.symbols[i].kind == BindingKind::kCapture ||
          tree_.symbols[i].kind == BindingKind::kClassInner ||
          tree_.symbols[i].kind == BindingKind::kCaptureRequirement ||
          tree_.symbols[i].kind == BindingKind::kModule ||
          tree_.symbols[i].kind == BindingKind::kFunctionSelf ||
          tree_.symbols[i].kind == BindingKind::kCatchParameter)
        continue;
      const SymbolId symbol{static_cast<std::uint32_t>(i)};
      const TreeOriginId origin{static_cast<std::uint32_t>(tree_.origins.size())};
      tree_.origins.emplace_back(BindingOrigin{symbol});
      std::optional<ExprId> initializer;
      if (tree_.hole == symbol) {
        initializer = ExprId{static_cast<std::uint32_t>(tree_.expressions.size())};
        PushSyntax(tree_.expressions, {EmptyObjectExpr{}, origin});
      }
      Append(root, Statement(DeclarationStmt{symbol, initializer}, origin));
    }
    // Formal defaults execute before the body. MethodEntry copies execute once
    // after private declarations, outside all loops and before original ops.
    for (const auto expression : forest_.invocation_saves) {
      Append(root, Statement(ExpressionStmt{expression}, tree_.expressions[expression.value].origin));
    }
    if (entry_range_) EmitCopies(*entry_range_, root);
    PushSyntax(tasks_, {control_.entry, root});
    while (!tasks_.empty() || !gate_resumes_.empty()) {
      if (!gate_resumes_.empty() && gate_resumes_.back().pending == tasks_.size()) {
        const auto resume = gate_resumes_.back();
        gate_resumes_.pop_back();
        const auto& part = control_.nodes[resume.predicate.value];
        EmitGates(resume.wrapper, resume.gates, &part, DecisionPredicate(part),
                  resume.selected_taken, false);
        continue;
      }
      const auto task = tasks_.back();
      tasks_.pop_back();
      std::optional<ControlId> next = task.control;
      while (next && next != task.stop) {
        const auto& region = control_.nodes[next->value];
        const auto following = enumeration_ && enumeration_->continuations[next->value] ?
            enumeration_->continuations[next->value]->next : region.next;
        if (enumeration_ && next->value < exceptions_->control.units.size()) {
          if (const auto* source = std::get_if<TryControlUnit>(&exceptions_->control.units[next->value]);
              source && enumeration_->forwarded_regions[source->region.value]) {
            next = following;
            continue;
          }
        }
        if(control_.switches && next->value<switch_entries_.size() && switch_entries_[next->value]) {
          const auto r=*switch_entries_[next->value];EmitSwitch(r,task.draft);
          next = SwitchContinuation(control_, control_.switches->regions[r]);
          continue;
        }
        if(const auto* port=std::get_if<SwitchPort>(&region.synthetic)) {
          const auto& evidence=control_.switches->ports[port->port];
          const bool edge_in_body = evidence.kind == SwitchPortKind::kMatchBreak ||
                                    evidence.kind == SwitchPortKind::kMissBreak;
          const bool entry_break = edge_in_body || evidence.kind == SwitchPortKind::kGroupBreak;
          if (edge_in_body) EmitEdge(evidence.edge, task.draft);
          if(evidence.kind==SwitchPortKind::kBreak || entry_break) {
            const auto slot = control_.switches->BreakSlot(evidence.region,graph_.edges[evidence.edge.value].target);
            Require(slot && *slot < switch_statements_.size() && switch_statements_[*slot],Error::kControl);
            const TreeOriginId origin{static_cast<std::uint32_t>(tree_.origins.size())};
            tree_.origins.emplace_back(EdgeOrigin{evidence.edge});
            Append(task.draft,Statement(BreakStmt{*switch_statements_[*slot]},origin));
          }else Require(evidence.kind==SwitchPortKind::kFallThrough,Error::kControl);
          next=entry_break ? std::nullopt : region.next;continue;
        }
        if (std::holds_alternative<ControlForward>(region.synthetic)) { next = region.next; continue; }
        if (std::holds_alternative<RegionControl>(region.synthetic) || std::holds_alternative<RegionTransfer>(region.synthetic)) {
          // A native acquisition can be inside a label whose continuation
          // owns the loop. Visit that label before the continuation.
          const bool resume = (enumeration_ || iteration_) &&
              std::holds_alternative<RegionControl>(region.synthetic) && following && following != task.stop;
          if (resume) PushSyntax(tasks_, {*following, task.draft, task.stop});
          EmitRegion(*next, region, task.draft);
          if (resume) { next = task.stop; break; }
        }
        else if (!std::holds_alternative<std::monostate>(region.synthetic)) EmitLoop(*next, region, task.draft);
        else if (exceptions_) EmitExceptionUnit(*next, task.draft);
        else EmitBlock(region, task.draft, false, forward_prefixes_.empty()?0:forward_prefixes_[region.block.value].value_or(0));
        if (enumeration_ && next->value < exceptions_->control.units.size()) {
          if (const auto* phase = std::get_if<PhaseControlUnit>(&exceptions_->control.units[next->value])) {
            const auto& identity = graph_.phases[phase->block.value];
            if (identity.phase == analysis::ExceptionPhase::kCommit && identity.operation) {
              const auto member = evaluation_.for_in->operations[identity.operation->value];
              if (member && member->role == ForInRole::kDecision) {
                const auto& placement = enumeration_->loops[member->loop];
                next = placement.loop ? placement.body : following;
                continue;
              }
            }
          }
        }
        if(iteration_ && next->value<exceptions_->control.units.size()) {
          if(const auto* phase=std::get_if<PhaseControlUnit>(&exceptions_->control.units[next->value])) {
            const auto& p=graph_.phases[phase->block.value];
            if(p.phase==analysis::ExceptionPhase::kCommit && p.operation) {
              if (const auto* route = YieldReturnBranch(evaluation_, *p.operation)) {
                next = route->continuation; continue;
              }
              const auto m=evaluation_.for_of->operations[p.operation->value];
              if(m && m->role==ForOfRole::kDecision){next=iteration_->loops[m->protocol.value].body;continue;}
            }
          }
        }
        next = following;
      }
      Require(!task.stop || next == task.stop, Error::kControl);
    }
    if (enumeration_) for (std::uint32_t o = 0; o < graph_.ops.size(); ++o) {
      if (enumeration_->forwarded_operations[o] && graph_.ops[o].life == analysis::ValueLife::kLive) {
        const auto l = *enumeration_->forwarded_operations[o];
        Require(enumeration_statements_[l].has_value(), Error::kControl);
        tree_.operations.push_back({{o}, *enumeration_statements_[l]});
      }
    }
    if(iteration_)for(std::uint32_t o=0;o<graph_.ops.size();++o){if(ForOfOperation(evaluation_,{o}) && !iteration_recorded_[o]) {
      const auto l=evaluation_.for_of->operations[o]->protocol.value;
      Require(IterationStatement(l).has_value(),Error::kControl);
      tree_.operations.push_back({{o},*IterationStatement(l)});iteration_recorded_[o]=1;
    }}
    // Both class and standalone results outlive assembly. Every anchor
    // already has its final ID, including those on enclosing boundaries.
    tree_.anchors.assign(anchors_.begin(), anchors_.end());
    Flatten();
    ReleaseStorage(drafts_, links_, tasks_, gate_resumes_, decision_path_, decision_roots_, anchors_);
    LabelTree();
    if (class_input_) {
      Require(!iteration_ || !iteration_->retained_close_count, Error::kControl);
      return {std::move(tree_),
              {},
              std::move(forest_.bindings),
              std::move(forest_.operations)};
    }
    ReleaseAssemblyStorage();
    if (iteration_ && iteration_->retained_close_count) {
      if (RecoverCompletions()) {
        CheckIterationRecovery();
        return FinishFunction();
      }
      // Physical continuations still need an independently recovered source action.
      Fail(Error::kControl, CompletionError::kRetainedContinuation, TreeObligation::kCompletion);
    }
    if ((iteration_ || enumeration_) && HasYieldCleanup()) {
      if (!RecoverCompletions()) CheckSemantics();
      CheckIterationRecovery();
      return FinishFunction();
    }
    if(iteration_ && purpose_==TreeBuildPurpose::kFunction) {
      CheckSemantics();
      CheckIterationRecovery();
      return FinishFunction();
    }
    if(iteration_) {
      CompactTreeStorage();
      auto assembly = AssemblyFacts(true);
      flow_ = CheckDraftFlow(assembly);
      enumeration_.reset();

      return FinishFunction();
    }
    if (enumeration_) {
      CheckSemantics();
      CheckIterationRecovery();
      return FinishFunction();
    }
    if (forest_.recovery_stop) {
      const auto checked = VerifyTreeStructure(tree_);
      if (const auto* error = std::get_if<TreeStructureError>(&checked)) {
        if (*error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
        Fail(Error::kStructure, *error, TreeObligation::kStructure);
      }
    } else {
      RecoverCompletions();
      CheckSemantics();
    }
    return FinishFunction();
  }

 private:
  TreeAssemblyFacts AssemblyFacts(bool transfer_protocols = false, const CompletionPlan* completions = nullptr) {
    auto* iteration = transfer_protocols && iteration_ ? &*iteration_ : nullptr;
    auto* enumeration = transfer_protocols && enumeration_ ? &*enumeration_ : nullptr;
    return TreeAssemblyFacts{graph_, control_, evaluation_, exceptions_, logicals_, iteration, enumeration, completions};
  }
  void CompactTreeStorage() {
    // After the last structural edit, references use stable IDs. Recover
    // unused arena capacity before retaining syntax alongside later methods.
    // Both buffers must fit during each move.
    const auto compact_arena = [&]<class T>(std::vector<T>& items, bool exact = false) {
      const auto used = items.size();
      const auto reserved = items.capacity();
      if (used == reserved || (!exact && used >= reserved - used)) return;
      {
        std::vector<T> compact;
        Grow(compact, used);
        if (compact.capacity() < reserved) {
          compact.assign(std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
          items.swap(compact);
        }
      }
    };
    compact_arena(tree_.expressions, true);
    compact_arena(tree_.statements, true);
    compact_arena(tree_.origins);
    compact_arena(tree_.scopes, true);
    compact_arena(tree_.origin_parts);
    compact_arena(tree_.children);
    compact_arena(tree_.operations);
    compact_arena(tree_.arguments);
  }
  ExceptionFunctionDraft FinishFunction() {
    return {std::move(tree_), std::move(flow_), {}, {}};
  }
  // A scoped witness prevents nested emission from leaking a stale PC/owner.
  // It is fixed-size stack state; no indexing or admission decisions change.
  struct WitnessScope {
    const TreeBuilder& builder;
    TreeFailureEvidence previous;
    WitnessScope(const TreeBuilder& owner, TreeObligation obligation, TreeLocation location)
        : builder(owner), previous(owner.witness_) {
      location.method = owner.syntax_.method;
      owner.witness_ = {obligation, location, {}, {}};
    }
    ~WitnessScope() { builder.witness_ = previous; }
  };
  TreeLocation At(analysis::OpId id) const { return OperationLocation(graph_, id, syntax_.method); }
  TreeLocation At(const ControlNode& node) const {
    TreeLocation result; result.method = syntax_.method; result.block = node.block;
    result.control = ControlId{static_cast<std::uint32_t>(&node - control_.nodes.data())};
    if (const auto* loop = std::get_if<LoopControl>(&node.synthetic)) {
      result.synthetic = TreeSyntheticLocation{ControlOriginKind::kLoop, loop->loop.value}; result.block.reset();
    } else if (const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic)) {
      result.synthetic = TreeSyntheticLocation{ControlOriginKind::kLoopTransfer, transfer->loop.value}; result.block.reset();
    } else if (exceptions_ && result.control->value < exceptions_->control.units.size()) {
      std::visit([&](const auto& unit) {
        using T = std::decay_t<decltype(unit)>;
        if constexpr (std::is_same_v<T, PhaseControlUnit>) {
          result.block = unit.block;
          if (unit.block.value < graph_.phases.size())
            if (const auto operation = graph_.phases[unit.block.value].operation) {
              const auto control = result.control; result = At(*operation); result.control = control;
            }
        } else if constexpr(std::is_same_v<T, ProtocolCloseUnit>) {
          result.block.reset();result.pc.reset();result.working_pc.reset();
          result.synthetic=TreeSyntheticLocation{ControlOriginKind::kProtocolClose,unit.protocol.value};
        } else {
          result.block.reset();
          result.synthetic = TreeSyntheticLocation{std::is_same_v<T, TryControlUnit>
              ? ControlOriginKind::kTry : ControlOriginKind::kTryExit, unit.region.value};
        }
      }, exceptions_->control.units[result.control->value]);
    }
    return result;
  }
  void Require(bool condition, Error error, std::optional<TreeObligation> obligation = {}) const {
    if (condition) return;
    FunctionTreeFailure failure{error}; failure.method = syntax_.method;
    failure.tree = witness_; failure.tree->location.method = syntax_.method;
    if (obligation) failure.tree->obligation = *obligation;
    throw failure;
  }
  template<class Cause> [[noreturn]] void Fail(Error kind, Cause cause, TreeObligation obligation) const {
    FunctionTreeFailure failure{kind}; failure.method = syntax_.method;
    failure.cause = cause; failure.tree = witness_;
    failure.tree->location.method = syntax_.method; failure.tree->obligation = obligation;
    throw failure;
  }
  mutable TreeFailureEvidence witness_{TreeObligation::kPlacement, {}};
  bool HasYieldCleanup() {
    for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
      if (NeedsYieldCleanup(graph_, evaluation_, {i})) return true;
    }
    return false;
  }
  // Preserve the same orphan evidence as the final semantic check. The caller
  // can then request an independently verified iterator layout.
  TreeFlow CheckDraftFlow(TreeAssemblyFacts& assembly) {
    TreeLocation location;
    TreeCensusFailure census;
    auto checked = VerifyExceptionTreeFlow(graph_, *exceptions_, evaluation_, tree_,
        TreeControlCheck::kReuseInBuild, &location, &census, nullptr, &assembly);
    iteration_.reset();
    if (const auto* error = std::get_if<TreeFlowError>(&checked)) {
      if (*error == TreeFlowError::kWorkLimit) throw Error::kWorkLimit;
      if (*error == TreeFlowError::kResourceLimit) throw Error::kResourceLimit;
      WitnessScope witness(*this, TreeObligation::kFlow, location);
      if (census.kind != TreeCensusError::kNone) witness_.census = census;
      Fail(Error::kSemantics, *error, TreeObligation::kFlow);
    }
    return std::get<TreeFlow>(std::move(checked));
  }
  bool RecoverCompletions() {
    WitnessScope witness(*this, TreeObligation::kCompletion, {});
    if (!exceptions_) return false;
    auto result = BuildCompletionPlan(graph_, exceptions_->regions, exceptions_->control,
        evaluation_);
    if (const auto* error = std::get_if<CompletionError>(&result)) {
      if (*error == CompletionError::kWorkLimit) throw Error::kWorkLimit;
      if (*error == CompletionError::kResourceLimit) throw Error::kResourceLimit;
      Fail(Error::kControl, *error, TreeObligation::kCompletion);
    }
    const auto& plan = std::get<CompletionPlan>(result);
    if (plan.finalizers.empty() && plan.yield_returns.empty() && plan.retained_returns.empty()) return false;
    // The checked iterator view is returned by TreeFlow. Enumeration keeps
    // its original view for final verification because the intermediate flow
    // does not return that view.
    auto assembly = TreeAssemblyFacts{graph_, control_, evaluation_, exceptions_, logicals_,
        iteration_ ? &*iteration_ : nullptr, nullptr, &plan};
    std::optional<TreeFlow> flow{CheckDraftFlow(assembly)};

    const bool notified = flow->for_of && !plan.retained_returns.empty() &&
        std::ranges::all_of(plan.retained_returns, [&](const auto& route) {
          return flow->for_of->closes[route.close.value].has_value();
        });
    try { if (!notified) RecoverFinalizers(graph_, evaluation_, plan, *flow, tree_);
    } catch (TreeFlowError error) { Fail(Error::kSemantics, error, TreeObligation::kFlow);
    } catch (TreeStructureError error) {
      throw error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
    }

    if (flow->for_of) {
      // The AST edit leaves the graph, protocol plan and original edges in
      // place. Lend the same checked iterator view to inverse verification.
      iteration_.emplace(std::move(flow->for_of->view));
      flow.reset();
    }
    // Completion projection introduces block exits and can move existing loop
    // transfers. Reassign labels from actual syntax ancestry before verification.
    LabelTree();
    const bool retained = notified || std::ranges::any_of(tree_.finalizers,
        [](const auto& finalizer) { return !finalizer.retained_returns.empty(); });
    if (retained) {
      CheckSemantics(&plan);
      // This certificate is destroyed before the draft is handed off.
    }
    result = CompletionError::kInput;
    return retained;
  }
  void LabelTree() {
    const auto capacity = tree_.labels.capacity();
    const auto labels = AssignTreeLabels(tree_);
    if (const auto* error = std::get_if<TreeStructureError>(&labels)) {
      if (*error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
      Fail(Error::kStructure, *error, TreeObligation::kStructure);
    }
    // The label pass already admitted its traversal. Only growth of the
    // syntax-owned label column outlives it.
  }
  [[noreturn]] void FailCellScope(std::optional<CellScopeEscape> escape) {
    if (escape) {
      FunctionTreeFailure failure{Error::kBinding};
      failure.method = syntax_.method;
      if (const auto* capture = std::get_if<DeferredCaptureScopeEscape>(&*escape)) {
        failure.tree = TreeFailureEvidence{TreeObligation::kDeferredDeclaration,
            At(capture->creation), At(capture->declaration)};
      } else if (const auto* forward = std::get_if<ForwardAccessScopeEscape>(&*escape)) {
        failure.tree = TreeFailureEvidence{TreeObligation::kBindings,
            At(forward->access), At(forward->declaration)};
      } else {
        const auto& loop = std::get<LoopCellScopeEscape>(*escape);
        failure.tree = TreeFailureEvidence{TreeObligation::kBindings,
            At(loop.access), At(loop.allocation)};
      }
      failure.cell_scope_escape = std::move(escape);
      throw failure;
    }
    Fail(Error::kBinding, std::monostate{}, TreeObligation::kBindings);
  }
  void CheckCellLifetimes() {
    WitnessScope witness(*this, TreeObligation::kBindings, {});
    Require(evaluation_.cells && evaluation_.cells->environments, Error::kBinding);
    const auto& states = *evaluation_.cells->environments;
    std::optional<CellScopeEscape> escape;
    auto lifetimes = BuildPhasedCellLifetimes(graph_, states, evaluation_.cells->cells,
        *exceptions_, evaluation_.for_of ? &*evaluation_.for_of : nullptr,
        iteration_ ? &*iteration_ : nullptr, evaluation_.cells->deferred, &escape);
    if (const auto* error = std::get_if<CellLifetimeError>(&lifetimes)) {
      if (*error == CellLifetimeError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == CellLifetimeError::kWorkLimit) throw Error::kWorkLimit;
      FailCellScope(std::move(escape));
    }
    auto& scopes = std::get<CellLifetimes>(lifetimes);

    const auto& plan = *evaluation_.cells;
    if (std::any_of(plan.cells.renewals.begin(), plan.cells.renewals.end(), [](const auto& row) {
          return std::holds_alternative<CarriedCellBinding>(row.binding);
        })) {
      auto scheduled = BuildCarriedLifetimes(graph_, states, plan.cells, scopes,
          *exceptions_, plan.identities.canonical, &escape);
      if (const auto* error = std::get_if<CarryPlacementFailure>(&scheduled)) {
        if (error->kind == CarryPlacementError::kResourceLimit) throw Error::kResourceLimit;
        if (error->kind == CarryPlacementError::kWorkLimit) throw Error::kWorkLimit;
        FailCellScope(std::move(escape));
      }
      carried_.emplace(std::get<CarriedLifetimes>(std::move(scheduled)));

    }
    decision_declarations_ = std::move(scopes.decision_declarations);
    // This candidate never authorizes hoisting. Tree semantics independently
    // checks allocation origins, declaration placement and actual use scopes.
  }
  template <class T, class A> void Grow(std::vector<T, A>& values, std::size_t count) {
    if (count <= values.capacity()) return;
    values.reserve(count);
  }
  template<class T, class A> void PushSyntax(std::vector<T, A>& items, std::type_identity_t<T> value) {
    Require(GrowSyntax(items, 1), Error::kResourceLimit);
    items.push_back(std::move(value));
  }
  template<class T, class A, class... Rest> void ReleaseStorage(std::vector<T, A>& items, Rest&... remaining) {
    std::vector<T, A>{items.get_allocator()}.swap(items);
    (ReleaseStorage(remaining), ...);
  }
  void ReleaseAssemblyStorage() {
    // The source tree now owns the actual syntax. Structural and semantic
    // checkers use it and the original input, leaving only the checked
    // selections and protocol views available for the handoff.
    auto& bindings = forest_.bindings;
    ReleaseStorage(bindings.values, bindings.symbols, bindings.cycle_bases, bindings.cells,
        bindings.parameters.formals, bindings.catch_slots, bindings.updates, forest_.calls.operations);
    ReleaseStorage(forest_.initializers, forest_.operations, forest_.initializations,
        forest_.for_of_exits, forest_.close_assignments, forest_.edge_assignments, forest_.edges,
        forest_.throw_assignments, forest_.throws, forest_.catch_assignments, forest_.catches);
    ReleaseStorage(selection_paths_, branch_polarity_, logical_branches_, original_prefixes_,
        iteration_drafts_, iteration_parents_, exhaustion_drafts_, break_drafts_, single_pass_statements_,
        iteration_recorded_, enumeration_drafts_, enumeration_parents_, enumeration_exhaustion_drafts_,
        switch_entries_, switch_tests_, switch_statements_, deferred_drafts_, carry_pending_, name_order_,
        reserved_names_, edge_ranges_, loops_, regions_, forward_prefixes_, catch_symbols_,
        embedded_stage_entries_, catch_ranges_, throw_ranges_, decision_declarations_);
  }
  bool PlainFieldValue(PropertyId id) const {
    const auto& property = tree_.properties[id.value];
    return property.kind == ObjectPropertyKind::kData &&
        property.name_setting == analysis::PropertyNameSetting::kNone;
  }
  bool LocalCloseStage(const ThrowExpressions& stage) const {
    const auto entry = stage.placement.operation;
    if (!iteration_ || stage.root != entry || entry.value >= iteration_->close_stages.before.size()) return false;
    const auto site = iteration_->close_stages.before[entry.value];
    return site && iteration_->StageEntry(site->unit).edge == stage.placement.edge;
  }
  bool InlineCloseStage(const ThrowExpressions& stage) const {
    // Evaluation has assigned the throwing operation to an operand. Its
    // private close save follows that owner to the operation's Before entry.
    const auto& placement = evaluation_.operations[stage.root.value];
    if (!placement.consumer ||
        (placement.kind != EvaluationKind::kInline &&
         (placement.kind != EvaluationKind::kNestedLiteral ||
          placement.consumer != NestedLiteralUse(evaluation_, stage.root))) ||
        !LocalCloseStage(stage))
      return false;
    const auto& input = graph_.uses[placement.consumer->value];
    const auto* consumer = std::get_if<analysis::OpId>(&input.owner);
    if (input.role == analysis::OperandRole::kStoredValue && consumer)
      if (const auto property = forest_.Initializer(*consumer))
        return PlainFieldValue(*property);
    return true;
  }
  bool InlineLiteralStage(const ThrowExpressions& stage) const {
    if (evaluation_.exception_stage_domain != ExceptionStageDomain::kUniform ||
        evaluation_.phase_compositions.empty()) return false;
    const auto id = stage.root;
    // A checked field prefix already executes inside the literal value.
    // Preserve its save there so an earlier throwing sibling cannot bypass
    // the value after the save. The field's own tail still follows its operands.
    if (stage.placement.operation != id && LiteralFieldPrefix(evaluation_, id)) return true;
    if (evaluation_.logical_objects.empty() || !evaluation_.logical_objects[id.value]) return false;
    const auto kind = evaluation_.operations[id.value].kind;
    return kind == EvaluationKind::kInline || kind == EvaluationKind::kNestedLiteral;
  }
  void Reserve() {
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    const auto original_controls=exceptions_?exceptions_->control.units.size():graph_.blocks.size();
    Require(original_controls<=control_.nodes.size(),Error::kControl);
    const auto synthetic = control_.nodes.size() - original_controls;
    const auto carried_bindings = carried_ ? carried_->loop_cells.size() : 0;
    for (const auto& stage : forest_.throws) {
      const auto property = forest_.Initializer(stage.root);
      if (!property) {
        const bool composed = InlineLiteralStage(stage);
        const bool local = InlineCloseStage(stage);
        field_prefixes_ += composed || local;
        has_inline_literal_stages_ |= composed;
        has_inline_close_operand_ |= local && evaluation_.operations[stage.root.value].kind == EvaluationKind::kInline;
        continue;
      }
      if (stage.placement.operation == stage.root) {
        if (PlainFieldValue(*property)) {
          ++field_snapshots_;
          has_close_field_tails_ |= LocalCloseStage(stage);
        }
      } else field_prefixes_ += PlainFieldValue(*property);
    }
    if (!field_prefixes_ && !has_close_field_tails_ && logicals_.empty()) field_snapshots_ = 0;
    Require(forest_.bindings.symbols.size() <= kMaxId &&
        syntax_.modules.size() <= kMaxId - forest_.bindings.symbols.size() &&
        carried_bindings <= kMaxId - forest_.bindings.symbols.size() - syntax_.modules.size() &&
        field_snapshots_ <= kMaxId - forest_.bindings.symbols.size() - syntax_.modules.size() - carried_bindings,
        Error::kResourceLimit);
    const bool extra_self = syntax_.signature_uses_self && !forest_.bindings.self;
    const auto body_symbols = forest_.bindings.symbols.size() + syntax_.modules.size() + carried_bindings + field_snapshots_;
    Require(body_symbols < kMaxId - extra_self, Error::kResourceLimit);
    const auto symbols = body_symbols + extra_self;
    Require(tree_.names.size() <= kMaxId - symbols &&
        tree_.origins.size() <= kMaxId - symbols &&
        synthetic <= kMaxId - symbols - tree_.origins.size(), Error::kResourceLimit);
    Grow(tree_.names, tree_.names.size() + symbols);
    Grow(tree_.origins, tree_.origins.size() + symbols + synthetic);
    Grow(tree_.symbols, symbols);
    Grow(tree_.parameters, forest_.bindings.SourceParameterCount());
    Grow(tree_.captures, syntax_.captures.size());
    if (class_input_ && evaluation_.cells)
      Grow(tree_.capture_requirements, evaluation_.cells->cells.cells.size());
    Grow(tree_.modules, syntax_.modules.size());
    Grow(anchors_, graph_.ops.size());
    Grow(tree_.operations, graph_.ops.size());
    Grow(name_order_, forest_.bindings.SourceParameterCount());
    Grow(reserved_names_, constants_.name_count);
    Grow(loops_, control_.loops.size());
    loops_.resize(control_.loops.size());
    if (exceptions_) {
      Grow(catch_symbols_, graph_.blocks.size()); catch_symbols_.resize(graph_.blocks.size());
      Grow(catch_ranges_, graph_.blocks.size()); catch_ranges_.resize(graph_.blocks.size());
      Grow(throw_ranges_, graph_.ops.size()); throw_ranges_.resize(graph_.ops.size());
      for (std::size_t i = 0; i < forest_.catches.size(); ++i) {
        const auto block = forest_.catches[i].block.value;
        Require(block < catch_ranges_.size() && !catch_ranges_[block], Error::kControl);
        catch_ranges_[block] = i;
      }
      for (std::size_t i = 0; i < forest_.throws.size(); ++i) {
        const auto op = forest_.throws[i].placement.operation.value;
        Require(op < throw_ranges_.size() && !throw_ranges_[op], Error::kControl);
        throw_ranges_[op] = i;
      }
    }
    if (!forest_.edges.empty()) {
      Grow(edge_ranges_, graph_.edges.size());
      edge_ranges_.resize(graph_.edges.size());
      for (std::size_t i = 0; i < forest_.edges.size(); ++i) {
        const auto* incoming = std::get_if<analysis::EdgeId>(&forest_.edges[i].incoming);
        if (!incoming) {
          Require(!entry_range_, Error::kControl);
          entry_range_ = i;
          continue;
        }
        const auto edge = *incoming;
        Require(edge.value < edge_ranges_.size() && !edge_ranges_[edge.value], Error::kControl);
        edge_ranges_[edge.value] = i;
      }
    }
  }
  std::optional<NameId> DebugBindingName(const BindingSource& binding) const {
    const auto& hints = syntax_.debug_names;
    if (hints.empty()) return {};
    std::optional<analysis::ValueId> value;
    if (const auto* snapshot = std::get_if<SnapshotBinding>(&binding)) value = snapshot->value;
    if (const auto* phi = std::get_if<PhiBinding>(&binding)) value = phi->value;
    if (!value) return {};
    const auto hint = std::lower_bound(hints.begin(), hints.end(), *value,
        [](const auto& candidate, auto target) { return candidate.value < target; });
    if (hint == hints.end() || hint->value != *value) return {};
    return hint->name;
  }
  void ReservedNames() {
    // Inlined branch values do not declare names. Only reserve debug hints
    // for materialized bindings, including the surviving merge symbol.
    std::vector<bool> debug_only;
    if (!syntax_.debug_names.empty()) {
      debug_only.resize(constants_.name_count);
      for (const auto& hint : syntax_.debug_names) {
        Require(hint.name.value < debug_only.size() && hint.value.value < graph_.values.size(), Error::kName);
        debug_only[hint.name.value] = true;
      }
      for (const auto& binding : forest_.bindings.symbols)
        if (auto id = DebugBindingName(binding)) reserved_names_.push_back(*id);
    }
    // Includes incoming aliases and textual global references. A generated
    // local must not capture either merely because its preferred name matches.
    for (std::size_t i = 0; i < constants_.name_count; ++i) {
      if (!debug_only.empty() && debug_only[i]) continue;
      reserved_names_.push_back(NameId{static_cast<std::uint32_t>(i)});
    }
    std::sort(reserved_names_.begin(), reserved_names_.end(), [&](NameId a, NameId b) {
      const auto& left = tree_.names[a.value];
      const auto& right = tree_.names[b.value];
      return left < right;
    });
  }
  bool EnclosingName(std::u16string_view text) {
    if (class_input_ && tree_.names[class_input_->name.value] == text)
      return true;
    if (constants_.sendable_class_scope) {
      if (text == constants_.sendable_class_name) return true;
    }
    return constants_.name_reservations && constants_.name_reservations->Contains(text);
  }
  bool UniqueReservedName(NameId candidate) {
    const auto& text = tree_.names[candidate.value];
    if (EnclosingName(text)) return false;
    const auto first = std::lower_bound(reserved_names_.begin(), reserved_names_.end(), text,
        [&](NameId id, std::u16string_view name) { return tree_.names[id.value] < name; });
    if (first == reserved_names_.end() || *first != candidate) return false;
    const auto next = first + 1;
    return next == reserved_names_.end() || tree_.names[next->value] != text;
  }
  std::optional<NameId> LocalName(const AllocatedCell& cell, std::size_t symbol) {
    const auto key = std::pair{cell.allocation.value, cell.slot.value};
    const auto found = std::lower_bound(syntax_.locals.begin(), syntax_.locals.end(), key,
        [&](const LocalNameSyntax& name, auto target) {
          return std::pair{name.allocation.value, name.slot.value} < target;
        });
    if (found == syntax_.locals.end() || found->allocation != cell.allocation || found->slot.value != cell.slot.value)
      return {};
    // A metadata spelling may be interned once but name distinct formal/cell
    // bindings. Preserve storage identity; actual parameter ownership wins.
    const auto& text = tree_.names[found->name.value];
    const auto parameter = std::lower_bound(name_order_.begin(), name_order_.end(), text,
        [&](NameId id, std::u16string_view name) {
          return tree_.names[id.value] < name;
        });
    if (parameter != name_order_.end()) {
      if (tree_.names[parameter->value] == text) {
        // The parameter and its captured copy remain separate bindings.
        // Keep the lexical stem without shadowing the initializer.
        auto captured = text + u"Captured";
        if (ReservedName(captured)) return {};
        return SyntheticName(captured, symbol);
      }
    }
    return UniqueReservedName(found->name) ? std::optional{found->name} : std::nullopt;
  }
  bool ReservedName(std::u16string_view text) {
    if (EnclosingName(text)) return true;
    const auto found = std::lower_bound(reserved_names_.begin(), reserved_names_.end(), text,
        [&](NameId id, std::u16string_view candidate) {
          const auto& name = tree_.names[id.value];
          return name < candidate;
        });
    if (found == reserved_names_.end()) return false;
    const auto& name = tree_.names[found->value];
    return name == text;
  }
  std::u16string CandidateName(std::u16string_view prefix, std::size_t index) {
    constexpr auto kMaxDigits = std::numeric_limits<std::size_t>::digits10 + 1;
    std::array<char, kMaxDigits> digits{};
    const auto converted = std::to_chars(digits.data(), digits.data() + digits.size(), index);
    Require(converted.ec == std::errc{}, Error::kName);
    const std::string_view suffix{digits.data(), static_cast<std::size_t>(converted.ptr - digits.data())};
    std::u16string text;
    text.reserve(prefix.size() + suffix.size());
    text.append(prefix);
    for (const auto ch : suffix) text.push_back(static_cast<char16_t>(ch));
    return text;
  }
  NameId SyntheticName(std::u16string_view prefix, std::size_t index) {
    auto text = CandidateName(prefix, index);
    // Preferred namespaces (arg/local/value/result/copy) are disjoint and
    // indexed by unique symbols. The fallback namespace has one monotone
    // counter across the function, so retries total at most reserved names +
    // generated symbols, not a fresh linear search for every declaration.
    while (ReservedName(text)) {
      Require(next_binding_name_ != std::numeric_limits<std::size_t>::max(), Error::kResourceLimit);
      text = CandidateName(u"binding", next_binding_name_++);
    }
    const NameId name{static_cast<std::uint32_t>(tree_.names.size())};
    tree_.names.push_back(std::move(text));
    return name;
  }
  bool CanNameSelf(NameId candidate) {
    const auto& name = tree_.names[candidate.value];
    if (!AllowsNamedSelf(tree_.callable) ||
        !IsSourceIdentifier(std::u16string_view{name})) return false;
    const auto conflicts = [&](NameId other) {
      Require(other.value < tree_.names.size(), Error::kName);
      const auto& text = tree_.names[other.value];
      return name == text;
    };
    for (const auto& parameter : syntax_.parameters) {
      if (parameter.name && conflicts(*parameter.name)) return false;
    }
    for (const auto& capture : syntax_.captures) { if (conflicts(capture.name)) return false; }
    for (const auto& module : syntax_.modules) { if (conflicts(module.name)) return false; }
    // Check once per owner, not once per frame read. A private binding also
    // avoids introducing a source-name environment around descendant functions.
    for (const auto& node : tree_.expressions) {
      if (std::holds_alternative<FunctionExpr>(node.expression)) return false;
      if (std::holds_alternative<RealmObjectExpr>(node.expression)) return false;
      if (std::holds_alternative<SymbolConstructorExpr>(node.expression)) return false;
      const auto* global = std::get_if<GlobalNameExpr>(&node.expression);
      if (global && conflicts(global->name)) return false;
    }
    return true;
  }
  void Bindings() {
    WitnessScope witness(*this, TreeObligation::kBindings, {});
    for (std::size_t i = 0; i < syntax_.locals.size(); ++i) {
      const auto& hint = syntax_.locals[i];
      Require(hint.allocation.value < graph_.ops.size() && hint.name.value < constants_.name_count, Error::kName);
      const auto* allocation = std::get_if<analysis::ValueEnvironmentPush>(&graph_.ops[hint.allocation.value].operation);
      Require(allocation && allocation->scope && hint.slot.value < allocation->slots &&
          IsSourceIdentifier(std::u16string_view{tree_.names[hint.name.value]}), Error::kName);
      if (i) Require(std::pair{syntax_.locals[i - 1].allocation.value, syntax_.locals[i - 1].slot.value} <
          std::pair{hint.allocation.value, hint.slot.value}, Error::kName);
    }
    tree_.parameter_scope = kParameterScope;
    tree_.body_scope = kBodyScope;
    if (!syntax_.captures.empty() || class_outer_)
      tree_.capture_scope = kCaptureScope;
    if (!syntax_.modules.empty())
      tree_.module_scope = ScopeId{static_cast<std::uint32_t>(kFunctionScopes + (tree_.capture_scope ? 1U : 0U))};
    // These scopes precede every body block and their IDs are fixed now.
    // Reserve the whole prefix before appending any of its rows.
    const bool self = forest_.bindings.self || syntax_.signature_uses_self;
    Grow(tree_.scopes, kFunctionScopes + tree_.capture_scope.has_value() +
        tree_.module_scope.has_value() + static_cast<bool>(class_input_) + self);
    PushSyntax(tree_.scopes, {ScopeKind::kParameters, tree_.capture_scope ? tree_.capture_scope : tree_.module_scope});
    PushSyntax(tree_.scopes, {ScopeKind::kFunctionBody, kParameterScope});
    if (tree_.capture_scope) PushSyntax(tree_.scopes, {ScopeKind::kCaptures, tree_.module_scope});
    if (tree_.module_scope) PushSyntax(tree_.scopes, {ScopeKind::kModule, {}});
    if (class_input_) {
      const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
      tree_.class_inner = FunctionTree::ClassScope{class_input_->scope.binding,
                                                   scope, class_input_->name};
      PushSyntax(tree_.scopes,
          {ScopeKind::kClassInner,
           tree_.capture_scope ? tree_.capture_scope : tree_.module_scope});
      tree_.scopes[kParameterScope.value].parent = scope;
    }
    std::optional<ScopeId> self_scope;
    if (self) {
      if (syntax_.module_entry) {
        Require(tree_.callable == CallableKind::kFunction && !tree_.inferred_name &&
            syntax_.parameters.empty() && !syntax_.signature_uses_self, Error::kBinding);
        // The VM created this callable before executing the entry. Preserve
        // its identity as an input to the module, without creating a function.
        tree_.self_form = SelfForm::kModuleEntryInput;
      } else if (tree_.callable == CallableKind::kDerivedConstructor && !syntax_.signature_uses_self) {
        // A derived class binds its constructor at creation. Keep the VM
        // identity until the enclosing class proves a printable inner name.
        tree_.self_form = SelfForm::kCreationBinding;
      } else {
        Require((AllowsNamedSelf(tree_.callable) || IsArrowCallable(tree_.callable)) && tree_.inferred_name &&
            tree_.inferred_name->value < tree_.names.size(), Error::kBinding);
        // This envelope also avoids shadowing globals in signature expressions.
        if (syntax_.signature_uses_self || !CanNameSelf(*tree_.inferred_name))
          tree_.self_form = SelfForm::kCreationBinding;
      }
      tree_.self = forest_.bindings.self;
      self_scope = ScopeId{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kFunctionSelf, tree_.scopes[kParameterScope.value].parent});
      tree_.scopes[kParameterScope.value].parent = self_scope;
    }
    for (std::size_t i = 0; i < forest_.bindings.SourceParameterCount(); ++i) {
      const ParameterSyntax rest{{}, NameEvidence::kSynthesized, true};
      const auto& input = syntax_.parameter_form == ParameterForm::kInvocationRest ? rest : syntax_.parameters[i];
      NameId name;
      auto evidence = input.evidence;
      if (input.name) {
        Require(input.name->value < constants_.name_count, Error::kName);
        const auto& text = tree_.names[input.name->value];
        Require(input.evidence != NameEvidence::kSynthesized && IsSourceIdentifier(std::u16string_view{text}), Error::kName);
        if (EnclosingName(text)) {
          name = SyntheticName(u"arg", i); evidence = NameEvidence::kSynthesized;
        } else name = *input.name;
      } else {
        Require(input.evidence == NameEvidence::kSynthesized, Error::kName);
        name = SyntheticName(u"arg", i);
      }
      name_order_.push_back(name);
      const SymbolId symbol{static_cast<std::uint32_t>(i)};
      tree_.symbols.push_back({kParameterScope, name, BindingKind::kParameter,
          DeclarationKind::kParameter, evidence, {}});
      tree_.parameters.push_back({symbol, {}, input.rest});
    }
    const auto less = [&](NameId left, NameId right) {
      const auto& a = tree_.names[left.value];
      const auto& b = tree_.names[right.value];
      return a < b;
    };
    std::sort(name_order_.begin(), name_order_.end(), less);
    for (std::size_t i = 1; i < name_order_.size(); ++i)
      Require(less(name_order_[i - 1], name_order_[i]), Error::kName);
    const auto add_self = [&](std::size_t i) {
      Require(self_scope && tree_.self == SymbolId{static_cast<std::uint32_t>(i)}, Error::kBinding);
      const bool named = tree_.self_form == SelfForm::kNamedFunction;
      const auto prefix = tree_.self_form == SelfForm::kModuleEntryInput ? u"moduleEntry" : u"self";
      const auto name = named ? *tree_.inferred_name : SyntheticName(prefix, i);
      tree_.symbols.push_back({*self_scope, name, BindingKind::kFunctionSelf,
          DeclarationKind::kConst, named ? NameEvidence::kMetadata : NameEvidence::kSynthesized, {}});
    };
    std::size_t next_capture = 0;
    for (std::size_t i = forest_.bindings.SourceParameterCount(); i < forest_.bindings.symbols.size(); ++i) {
      const auto& binding = forest_.bindings.symbols[i];
      if (const auto* caught = std::get_if<CatchParameterBinding>(&binding)) {
        Require(exceptions_ && caught->block.value < catch_symbols_.size() &&
            !catch_symbols_[caught->block.value], Error::kBinding);
        catch_symbols_[caught->block.value] = SymbolId{static_cast<std::uint32_t>(i)};
        // EmitTry assigns the actual handler scope before syntax verification.
        tree_.symbols.push_back({kBodyScope, SyntheticName(u"error", i), BindingKind::kCatchParameter,
            DeclarationKind::kCatchParameter, NameEvidence::kSynthesized, {}});
        continue;
      }
      if (std::holds_alternative<FunctionSelfBinding>(binding)) {
        add_self(i);
        continue;
      }
      if (const auto* cell = std::get_if<CellBinding>(&binding)) {
        Require(evaluation_.cells && cell->cell.value < evaluation_.cells->cells.cells.size(), Error::kBinding);
        if (std::holds_alternative<IncomingCell>(evaluation_.cells->cells.cells[cell->cell.value].storage)) {
          if (class_input_) {
            const auto address = std::get<IncomingCell>(
                evaluation_.cells->cells.cells[cell->cell.value].storage);
            const ClassSelfRequirement* requirement = nullptr;
            const auto key =
                std::tuple{class_input_->family, class_input_->member,
                           address.depth.value, address.slot.value};
            const auto& requirements = class_input_->scope.requirements;
            const auto found = std::lower_bound(
                requirements.begin(), requirements.end(), key,
                [&](const auto& r, auto k) {
                  return std::tuple{r.owner.family, r.owner.member,
                                    r.incoming.depth.value,
                                    r.incoming.slot.value} < k;
                });
            if (found != requirements.end() &&
                std::tuple{found->owner.family, found->owner.member,
                           found->incoming.depth.value,
                           found->incoming.slot.value} == key)
              requirement = &*found;
            Require(requirement && tree_.class_inner, Error::kCapture);
            if (requirement->kind == ClassSelfRequirementKind::kClassInner) {
              tree_.symbols.push_back({tree_.class_inner->scope,
                                       class_input_->name,
                                       BindingKind::kClassInner,
                                       DeclarationKind::kConst,
                                       NameEvidence::kMetadata,
                                       {}});
            } else {
              Require(tree_.capture_scope.has_value(), Error::kCapture);
              tree_.symbols.push_back({*tree_.capture_scope,
                                       SyntheticName(u"outer", i),
                                       BindingKind::kCaptureRequirement,
                                       DeclarationKind::kLet,
                                       NameEvidence::kSynthesized,
                                       {}});
              tree_.capture_requirements.push_back(
                  {SymbolId{static_cast<std::uint32_t>(i)},
                   {address.depth, address.slot},
                   requirement->domain});
            }
            continue;
          }
          Require(evaluation_.cells->incoming == IncomingCells::kConditional &&
              next_capture < syntax_.captures.size(), Error::kBinding);
          const auto& capture = syntax_.captures[next_capture++];
          Require(capture.cell == cell->cell && capture.name.value < constants_.name_count &&
              capture.target.owner != tree_.owner && tree_.capture_scope, Error::kBinding);
          tree_.symbols.push_back({*tree_.capture_scope, capture.name, BindingKind::kCapture,
              DeclarationKind::kLet, capture.evidence, {}});
          tree_.captures.push_back({SymbolId{static_cast<std::uint32_t>(i)}, capture.target});
          continue;
        }
        // Final scope is the actual allocation container, never a hoisted
        // function-wide approximation of a possibly per-iteration cell.
        const auto name = LocalName(std::get<AllocatedCell>(evaluation_.cells->cells.cells[cell->cell.value].storage), i);
        tree_.symbols.push_back({kBodyScope, name ? *name : SyntheticName(u"local", i),
            BindingKind::kLocal, DeclarationKind::kLet, name && name->value < constants_.name_count ? NameEvidence::kMetadata : NameEvidence::kSynthesized, {}});
        continue;
      }
      TemporaryReason reason;
      std::u16string_view prefix;
      if (std::holds_alternative<ForInKeyBinding>(binding)) {
        reason = TemporaryReason::kEnumerationKey; prefix = u"key";
      } else if (std::holds_alternative<ForOfKeyBinding>(binding)) {
        reason = TemporaryReason::kEnumerationKey; prefix = u"item";
      } else if (const auto* snapshot = std::get_if<SnapshotBinding>(&binding)) {
        reason = snapshot->reason; prefix = u"value";
      } else if (std::holds_alternative<PhiBinding>(binding)) {
        reason = TemporaryReason::kPhiJoin; prefix = u"result";
      } else if (std::holds_alternative<CycleBinding>(binding)) {
        reason = TemporaryReason::kParallelCopyCycle; prefix = u"copy";
      } else if (std::holds_alternative<CatchSlotBinding>(binding)) {
        Require(exceptions_ != nullptr, Error::kBinding);
        reason = TemporaryReason::kExceptionSnapshot; prefix = u"exception";
      } else if (std::holds_alternative<HoleTokenBinding>(binding)) {
        tree_.hole = SymbolId{static_cast<std::uint32_t>(i)};
        reason = TemporaryReason::kInternalSentinel; prefix = u"sentinel";
      } else if (const auto* update = std::get_if<UpdateBinding>(&binding)) {
        Require(update->producer.value < graph_.ops.size(), Error::kBinding);
        const auto* unary = std::get_if<analysis::ValueUnary>(&graph_.ops[update->producer.value].operation);
        Require(unary, Error::kBinding);
        reason = TemporaryReason::kNumericUpdate; prefix = u"update";
      } else if (std::holds_alternative<PostfixValueBinding>(binding)) {
        reason = TemporaryReason::kPostfixValue; prefix = u"previous";
      } else Fail(Error::kBinding, std::monostate{}, TreeObligation::kBindings);
      auto debug_name = DebugBindingName(binding);
      if (debug_name && !UniqueReservedName(*debug_name)) debug_name.reset();
      tree_.symbols.push_back({kBodyScope, debug_name ? *debug_name : SyntheticName(prefix, i),
          BindingKind::kCompilerTemporary, tree_.hole == SymbolId{static_cast<std::uint32_t>(i)} ? DeclarationKind::kConst : DeclarationKind::kLet,
          debug_name ? NameEvidence::kDebugRange : NameEvidence::kSynthesized, reason});
    }
    Require(next_capture == syntax_.captures.size(), Error::kBinding);
    for (const auto& alias : syntax_.modules) {
      Require(tree_.module_scope && alias.name.value < constants_.name_count, Error::kBinding);
      DeclarationKind declaration;
      switch (alias.access) {
        case ModuleAccess::kReadOnly: declaration = DeclarationKind::kConst; break;
        case ModuleAccess::kMutable: declaration = DeclarationKind::kLet; break;
        default: Fail(Error::kBinding, std::monostate{}, TreeObligation::kBindings);
      }
      const SymbolId symbol{static_cast<std::uint32_t>(tree_.symbols.size())};
      Require(!alias.local || alias.access == ModuleAccess::kMutable, Error::kBinding);
      tree_.symbols.push_back({alias.local ? kBodyScope : *tree_.module_scope, alias.name,
          alias.local ? BindingKind::kLocal : BindingKind::kModule, declaration, alias.evidence, {}});
      tree_.modules.push_back({symbol, alias.target, alias.access, alias.local});
    }
    if (constants_.sendable_class_scope) {
      constants_.sendable_class_scope->DeclareSendable(tree_, constants_.sendable_class_name);
      tree_.class_scope = constants_.sendable_class_scope;

    }
    if (syntax_.signature_uses_self && !forest_.bindings.self) {
      // The residual forest has already assigned the module/class symbol IDs.
      tree_.self = SymbolId{static_cast<std::uint32_t>(tree_.symbols.size())};
      add_self(tree_.symbols.size());
    }
  }
  TreeOriginId BodyOrigin() {
    // Removed entry copies/default prologues do not own the body braces.
    // Follow only the straight entry prefix; a live branch is itself a body
    // operation, so this never chooses one arm's source location for both.
    std::optional<ControlId> cursor = control_.entry;
    while (cursor) {
      const auto& node = control_.nodes[cursor->value];
      if (exceptions_ && std::holds_alternative<std::monostate>(node.synthetic)) {
        const auto& unit = exceptions_->control.units[cursor->value];
        if (const auto* region = std::get_if<TryControlUnit>(&unit)) {
          cursor = exceptions_->control.regions[region->region.value]->body;
          continue;
        }
        Require(std::holds_alternative<PhaseControlUnit>(unit), Error::kOrigin);
      }
      if (std::holds_alternative<ControlForward>(node.synthetic)) { cursor = node.next; continue; }
      if (const auto* region = std::get_if<RegionControl>(&node.synthetic)) {
        cursor=control_.forward_regions->regions[region->scope.value].body;continue;
      }
      if (const auto* loop = std::get_if<LoopControl>(&node.synthetic)) {
        cursor = control_.loops[loop->loop.value].body;
        continue;
      }
      Require(std::holds_alternative<std::monostate>(node.synthetic), Error::kOrigin);
      const auto& range = graph_.blocks[SourceBlock(node).value];
      for (std::uint32_t i = 0; i < range.op_count; ++i) {
        const auto& op = graph_.ops[range.first_op.value + i];
        if (op.life != analysis::ValueLife::kLive ||
            evaluation_.operations[range.first_op.value + i].kind == EvaluationKind::kElidedPure || evaluation_.operations[range.first_op.value + i].kind == EvaluationKind::kPostfixUpdate || evaluation_.operations[range.first_op.value + i].kind == EvaluationKind::kCellUpdate ||
            evaluation_.operations[range.first_op.value + i].kind == EvaluationKind::kAlias) continue;
        Require(op.origin.value < tree_.origins.size(), Error::kOrigin);
        return {op.origin.value};
      }
      Require(!node.arms, Error::kControl);
      cursor = node.next;
    }
    throw Error::kOrigin;
  }
  StmtId Statement(TreeStatement statement, TreeOriginId origin) {
    const StmtId id{static_cast<std::uint32_t>(tree_.statements.size())};
    PushSyntax(tree_.statements, {std::move(statement), origin});
    return id;
  }
  std::size_t Block(ScopeId scope, TreeOriginId origin, std::optional<ScopeId> activation = {}) {
    const auto id = Statement(BlockStmt{scope, 0, 0}, origin);
    PushSyntax(drafts_, {id, scope, activation.value_or(scope), {}, {}, 0});
    return drafts_.size() - 1;
  }
  std::size_t Arm(std::size_t parent, TreeOriginId origin,
                  std::optional<ControlId> first, analysis::EdgeId edge, bool copies = true) {
    const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
    PushSyntax(tree_.scopes, {ScopeKind::kBlock, drafts_[parent].scope});
    const auto draft = Block(scope, origin);
    if (copies) EmitEdge(edge, draft);
    if (first) PushSyntax(tasks_, {*first, draft});
    return draft;
  }
  void RequireNoCopies(analysis::EdgeId edge) const {
    if (!HasCopies(edge)) return;
    auto location = witness_.location; location.edge = edge;
    WitnessScope witness(*this, TreeObligation::kDecisionEdgeCopies, location);
    Require(false, Error::kControl);
  }
  // One rule for a protected branch, shared by ordinary and decision blocks.
  // Its successors belong to Commit; the condition (an expression root or a
  // logical value owned by its root) may be emitted there only across an
  // empty Before->Commit boundary with no phi writes.
  bool BranchCommitAdmissible(EvaluationKind kind, std::uint32_t edge_count,
                              analysis::EdgeId first_edge) const {
    return (kind == EvaluationKind::kRoot || kind == EvaluationKind::kLogicalValue) &&
           edge_count == 1 && !HasCopies(first_edge);
  }
  bool HasCopies(analysis::EdgeId edge) const {
    return !edge_ranges_.empty() && edge_ranges_[edge.value] &&
        forest_.edges[*edge_ranges_[edge.value]].count != 0;
  }
  void EmitEdge(analysis::EdgeId edge, std::size_t draft, bool on_exhaustion = false) {
    if (iteration_ && !on_exhaustion &&
        iteration_->exit_copies.Placement(edge) == ForOfCopyPlacement::kOnExhaustion) return;
    if (edge_ranges_.empty() || !edge_ranges_[edge.value]) return;
    EmitCopies(*edge_ranges_[edge.value], draft);
  }
  void EmitCopies(std::size_t range_id, std::size_t draft) {
    const auto& range = forest_.edges[range_id];
    for (std::uint32_t i = 0; i < range.count; ++i) {
      const auto expression = forest_.edge_assignments[range.first + i];
      Append(draft, Statement(ExpressionStmt{expression}, tree_.expressions[expression.value].origin));
    }
  }
  void Append(std::size_t draft, StmtId statement) {
    auto& block = drafts_[draft];
    const auto next = links_.size();
    PushSyntax(links_, {statement, {}});
    if (block.last) links_[*block.last].next = next;
    else block.first = next;
    block.last = next;
    ++block.count;
  }
  bool OwnedExpressionPrefix(analysis::OpId id) const {
    // Operand proofs own these original events inside their native
    // expression. Every block emitter must preserve that ownership, including
    // a block nested in a lazy decision RHS; a second root repeats evaluation.
    return LiteralFieldPrefix(evaluation_, id) || LiteralSelectionRoot(evaluation_, id) || evaluation_.argument_prefixes.Owns(id) ||
        (!original_prefixes_.empty() && original_prefixes_[id.value]) ||
        (id.value < evaluation_.phase_prefixes.size() && evaluation_.phase_prefixes[id.value]);
  }
  bool UseSiteSnapshot(analysis::OpId id) const {
    // The exact consuming use owns the expression, including super().
    // Native receiver storage removes the temporary, not that occurrence.
    return evaluation_.operations[id.value].kind == EvaluationKind::kPredicateSnapshot;
  }
  void MapLiteralInitializer(analysis::OpId id, std::optional<ExprId> expression) {
    if (IsArrayInitialization(evaluation_, id)) {
      Require(expression.has_value(), Error::kOwnership);
      tree_.operations.push_back({id, *expression});
      return;
    }
    const auto property = forest_.Initializer(id);
    Require(property.has_value(), Error::kOwnership);
    tree_.operations.push_back({id, *property});
  }
  std::optional<ExprId> EmitCheckedRead(analysis::OpId id, std::optional<ExprId> expression) {
    const auto peer = GuardedPeer(evaluation_, id);
    Require(peer && expression && forest_.operations[peer->value] == expression, Error::kOwnership);
    tree_.operations.push_back({id, *expression});
    if (GuardedInput(evaluation_, id)) return {};
    const auto owner = CheckedReadPlacement(evaluation_, *peer);
    Require(owner.has_value(), Error::kOwnership);
    if (owner == CheckedReadOwner::kRoot && !OwnedExpressionPrefix(*peer))
      return RootExpression(*peer, *expression);
    return {};
  }
  void EmitBlock(const ControlNode& region, std::size_t draft, bool selected_condition = false,
      std::uint32_t first = 0, std::optional<std::uint32_t> stop = {}) {
    const auto& block = graph_.blocks[SourceBlock(region).value];
    for (std::uint32_t j = first; j < stop.value_or(block.op_count); ++j) {
      const analysis::OpId id{block.first_op.value + j};
      WitnessScope witness(*this, TreeObligation::kExpressionOwnership, At(id));
      witness_.actual_owner = TreeLocation{}; witness_.actual_owner->statement = drafts_[draft].statement;
      const auto& op = graph_.ops[id.value];
      if (iteration_ && iteration_->exit_copies.ExhaustionRoot(id)) continue;
      if (forest_.recovery_stop && id == *forest_.recovery_stop) {
        Grow(tree_.recovery_issues, 1);
        tree_.recovery_issues.push_back({RecoveryReason::kUnsupportedOperation,
            graph_.origins[op.origin.value].pc, {}});
        Append(draft, Statement(UnrecoveredStmt{{0}}, TreeOriginId{op.origin.value}));
        return;
      }
      const auto& evaluation = evaluation_.operations[id.value];
      if (iteration_ && evaluation.kind == EvaluationKind::kForOfEvent) {
        EmitIteration(id,draft);continue;
      }
      if (enumeration_ && evaluation.kind == EvaluationKind::kForInEvent) {
        EmitEnumeration(id, draft); continue;
      }
      if (op.life != analysis::ValueLife::kLive) continue;
      // Stages belong to the certified Before entry, even when its branch
      // expression is owned by a later selection/Commit. Emit before either
      // branch shortcut; expression-embedded stages retain their own owner.
      if (exceptions_ && throw_ranges_[id.value] &&
          (embedded_stage_entries_.empty() || !embedded_stage_entries_[id.value])) {
        const auto& range = forest_.throws[*throw_ranges_[id.value]];
        EmitAssignments(forest_.throw_assignments, range.first, range.count, draft);
      }
      if (selected_condition && analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
        // A nested predicate selection owns its branch at Commit. Its Before
        // block remains in the condition path for edge correspondence only.
        if (exceptions_ && logical_branches_[id.value] &&
            logicals_[*logical_branches_[id.value]].prefix_parent) continue;
        Require(forest_.operations[id.value].has_value(), Error::kOwnership);
        tree_.operations.push_back({id, *forest_.operations[id.value]}); continue;
      }
      if (exceptions_ && analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
        // Branch successors belong to Commit. Its condition may be emitted
        // there only across an empty Before->Commit boundary, never phi writes.
        Require(BranchCommitAdmissible(evaluation.kind, block.edge_count, block.first_edge), Error::kControl);
        continue;
      }
      const TreeOriginId origin{op.origin.value};
      const auto expression = forest_.operations[id.value];
      const auto disposition = Disposition(evaluation.kind);
      if (evaluation.kind == EvaluationKind::kConcurrentNotification || IsAbsentHeritageTransport(graph_, evaluation_, op) ||
          disposition == EvaluationDisposition::kAnchor || disposition == EvaluationDisposition::kEnclosingAnchor ||
          disposition == EvaluationDisposition::kEnvironment) {
        // Pure elisions and effects supplied by enclosing syntax keep their
        // original lexical boundary for position and flow correspondence.
        const AnchorId anchor{static_cast<std::uint32_t>(anchors_.size())};
        anchors_.push_back({BlockBoundary{drafts_[draft].statement, drafts_[draft].count}, origin});
        tree_.operations.push_back({id, anchor});
        if (evaluation.kind == EvaluationKind::kEnvironment) EmitCells(id, draft, origin);
        continue;
      }
      if (evaluation.kind == EvaluationKind::kInitializer) {
        MapLiteralInitializer(id, expression);
        if (IsArrayInitialization(evaluation_, id)) continue;
        if (const auto owner = RetainedLiteralCommitOwner(evaluation_, id)) {
          Require(forest_.operations[owner->value].has_value(), Error::kOwnership);
          const auto expression = RootExpression(*owner, *forest_.operations[owner->value]);
          Append(draft, Statement(ExpressionStmt{expression}, {graph_.ops[owner->value].origin.value}));
        }
        continue;
      }
      if (GuardedPeer(evaluation_, id)) {
        if (const auto root = EmitCheckedRead(id, expression))
          Append(draft, Statement(ExpressionStmt{*root}, origin));
        continue;
      }
      if (evaluation.kind == EvaluationKind::kModuleGuard) {
        Require(expression.has_value(), Error::kOwnership);
        tree_.operations.push_back({id, *expression});
        continue;
      }
      if (analysis::IsValueOperation<analysis::ValueJump>(op.operation)) {
        const AnchorId anchor{static_cast<std::uint32_t>(anchors_.size())};
        anchors_.push_back({BlockBoundary{drafts_[draft].statement, drafts_[draft].count}, origin});
        tree_.operations.push_back({id, anchor});
        continue;
      }
      if (analysis::IsValueOperation<analysis::ValueDebugger>(op.operation)) {
        Require(!expression && !op.result, Error::kOwnership);
        const auto statement = Statement(DebuggerStmt{}, origin);
        Append(draft, statement);
        tree_.operations.push_back({id, statement});
        continue;
      }
      Require(expression.has_value(), Error::kOwnership);
      if (const auto declaration = forest_.Initialization(id)) {
        // A deferred cell is declared by its first store. Any scope narrowing
        // needs the independent private-lifetime proof.
        if (analysis::IsValueOperation<analysis::ValueLexicalStore>(op.operation)) {
          const auto cell = evaluation_.cells->cells.operations[id.value];
          Require(evaluation.kind == EvaluationKind::kRoot && cell && cell->value < deferred_drafts_.size(), Error::kBinding);
          // Keep the original allocation event. Fresh lifetime verification
          // proves private enclosure and activation count before publication.
          Require(deferred_drafts_[cell->value].has_value(), Error::kBinding);
          tree_.symbols[declaration->value].scope = drafts_[draft].scope;
        }
        const auto form = std::holds_alternative<analysis::SendableStore>(op.operation)
            ? DeclarationForm::kSendableFunction : DeclarationForm::kVariable;
        const auto statement = Statement(DeclarationStmt{*declaration, expression, form}, origin);
        Append(draft, statement);
        tree_.operations.push_back({id, statement});
      } else if (analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
        EmitBranch(id, region, block.first_edge, draft);
      } else if (const auto* returned = std::get_if<analysis::ValueReturn>(&op.operation)) {
        const bool implicit = tree_.derived_protocol && std::binary_search(
            tree_.derived_protocol->implicit_returns.begin(), tree_.derived_protocol->implicit_returns.end(), id);
        const bool without_await = tree_.callable == CallableKind::kAsyncGenerator && returned->direct_undefined;
        const auto statement = Statement(ReturnStmt{expression, implicit, without_await}, origin);
        Append(draft, statement);
        tree_.operations.push_back({id, statement});
      } else if (analysis::IsValueOperation<analysis::ValueThrow>(op.operation)) {
        const auto statement = Statement(ThrowStmt{*expression}, origin);
        Append(draft, statement);
        tree_.operations.push_back({id, statement});
      } else {
        tree_.operations.push_back({id, *expression});
        if (RetainedLiteralAllocation(evaluation_, id) || OwnedExpressionPrefix(id) ||
            evaluation.kind == EvaluationKind::kInline || UseSiteSnapshot(id) ||
            evaluation.kind == EvaluationKind::kNestedLiteral ||
            evaluation.kind == EvaluationKind::kPhiInput ||
            evaluation.kind == EvaluationKind::kLogicalLeft)
          continue;
        EmitRootStatement(id, *expression, draft);
      }
    }
    // A straight edge executes after the source block's operations and before
    // its successor. Branch copies belong inside their selected arm instead.
    if (!stop && !region.arms) {
      std::uint8_t normal = 0;
      for (std::uint8_t e = 0; e < block.edge_count; ++e) {
        const analysis::EdgeId edge{block.first_edge.value + e};
        if (exceptions_ && graph_.edges[edge.value].kind == analysis::FlowEdgeKind::kException) continue;
        Require(++normal == 1, Error::kControl);
        EmitEdge(edge, draft);
      }
    }
  }
  void EmitRootStatement(analysis::OpId id, ExprId expression, std::size_t draft) {
    const auto evaluated = RootExpression(id, expression);
    Append(draft, Statement(ExpressionStmt{evaluated}, {graph_.ops[id.value].origin.value}));
  }
  ExprId RootExpression(analysis::OpId id, ExprId expression) {
    if (!evaluation_.operations[id.value].temporary) return expression;
    const auto& op = graph_.ops[id.value];
    Require(op.result.has_value(), Error::kBinding);
    if (std::holds_alternative<NativeReceiverBinding>(forest_.bindings.values[op.result->value]))
      return expression; // Keep the initializing event; only later reads use this.
    const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[op.result->value]);
    Require(symbol != nullptr, Error::kBinding);
    if (IsInvocationBinding(forest_.bindings.symbols[symbol->value])) {
      const auto* read = std::get_if<SymbolExpr>(&tree_.expressions[expression.value].expression);
      Require(read && read->symbol == *symbol, Error::kBinding);
      return expression;
    }
    const ExprId evaluated{static_cast<std::uint32_t>(tree_.expressions.size())};
    PushSyntax(tree_.expressions, {AssignmentExpr{SymbolTarget{*symbol}, expression}, TreeOriginId{op.origin.value}});
    return evaluated;
  }
  void EmitDecisionBlock(const ControlNode& linear, std::size_t draft, analysis::OpId root) {
    const auto& path = DecisionBlock(linear);
    for (std::uint32_t i = 0; i < path.op_count; ++i) {
      const analysis::OpId id{path.first_op.value + i};
      WitnessScope witness(*this, TreeObligation::kExpressionOwnership, At(id));
      witness_.decision_entry = At(root);
      witness_.placement = evaluation_.operations[id.value].kind;
      const auto& owner = evaluation_.operations[id.value];
      if (owner.consumer && owner.consumer->value < graph_.uses.size()) {
        if (const auto* operation = std::get_if<analysis::OpId>(&graph_.uses[owner.consumer->value].owner))
          witness_.actual_owner = witness_.expected_owner = At(*operation);
      } else if (owner.kind == EvaluationKind::kRoot) witness_.actual_owner = At(id);
      const auto& op = graph_.ops[id.value];
      if (op.life != analysis::ValueLife::kLive) continue;
      Require(!forest_.recovery_stop || id != *forest_.recovery_stop, Error::kOwnership);
      const auto& placement = evaluation_.operations[id.value];
      if (exceptions_) {
        Require(exceptions_->ExpressionCatchScope(graph_, id) == exceptions_->ExpressionCatchScope(graph_, root),
            Error::kOwnership, TreeObligation::kCatchScope);
        // Keep each planned save at its Before entry in the lazy RHS.
        // TreeEdgeFlow checks the original edge, slot and input for both
        // per-throw and shared saves, independent of the enclosing syntax.
        if (throw_ranges_[id.value] && (embedded_stage_entries_.empty() || !embedded_stage_entries_[id.value])) {
          const auto& range = forest_.throws[*throw_ranges_[id.value]];
          for (std::uint32_t j = 0; j < range.count; ++j) {
            PushSyntax(decision_roots_, forest_.throw_assignments[range.first + j]);
          }
        }
        if (analysis::IsValueOperation<analysis::ValueBranch>(op.operation)) {
          Require(BranchCommitAdmissible(placement.kind, path.edge_count, path.first_edge), Error::kControl);
          continue;
        }
      }
      if (iteration_ && placement.kind == EvaluationKind::kForOfEvent) {
        Require(IsForOfTransport(graph_, evaluation_, id), Error::kOwnership);
        EmitIteration(id, draft); continue;
      }
      if (enumeration_ && placement.kind == EvaluationKind::kForInEvent) {
        // Verified key/enumerator transport belongs to the native loop even
        // inside a lazy condition. Keep its original occurrence mapping; it
        // does not acquire an independent eager expression at this boundary.
        Require(IsForInTransport(graph_, evaluation_, id), Error::kOwnership);
        EmitEnumeration(id, draft); continue;
      }
      // A projected method and its installation execute inside the
      // object literal. Keep each original boundary without replaying the
      // method as a separate expression in the lazy operand.
      if (placement.kind == EvaluationKind::kMemberProjection) {
        const auto owner = ObjectInstallationOwner(graph_, EvaluationMemberOwners(evaluation_), id.value);
        Require(owner.has_value(), Error::kOwnership);
        const auto kind = evaluation_.operations[owner->value].kind;
        Require((kind == EvaluationKind::kInline || kind == EvaluationKind::kRoot) &&
            !forest_.Initialization(*owner) &&
            forest_.operations[owner->value] &&
            std::holds_alternative<ObjectExpr>(tree_.expressions[forest_.operations[owner->value]->value].expression) &&
            exceptions_ && exceptions_->ExpressionCatchScope(graph_, *owner) == exceptions_->ExpressionCatchScope(graph_, id),
            Error::kOwnership);
      }
      // An initialized guard owns only its original boundary. The checked,
      // possibly-throwing read disposition deliberately cannot enter this path.
      if (placement.kind == EvaluationKind::kMemberProjection ||
          IsAbsentHeritageTransport(graph_, evaluation_, op) ||
          placement.kind == EvaluationKind::kConcurrentNotification || Disposition(placement.kind) == EvaluationDisposition::kAnchor ||
          analysis::IsValueOperation<analysis::ValueJump>(op.operation)) {
        const AnchorId anchor{static_cast<std::uint32_t>(anchors_.size())};
        anchors_.push_back({BlockBoundary{drafts_[draft].statement, drafts_[draft].count}, TreeOriginId{op.origin.value}});
        tree_.operations.push_back({id, anchor}); continue;
      }
      const auto expression = forest_.operations[id.value];
      if (placement.kind == EvaluationKind::kInitializer) {
        // A retained allocation needs a separate commit statement. This arm
        // can map initializers whose commit already belongs to literal syntax.
        Require(!RetainedLiteralCommitOwner(evaluation_, id), Error::kOwnership);
        MapLiteralInitializer(id, expression);
        continue;
      }
      witness_.ownership = ExpressionOwnershipError::kMissingExpression;
      Require(expression.has_value(), Error::kOwnership);
      witness_.ownership = ExpressionOwnershipError::kPlacement;
      if (GuardedPeer(evaluation_, id)) {
        if (const auto root = EmitCheckedRead(id, expression)) PushSyntax(decision_roots_, *root);
        continue;
      }
      // Module read and TDZ guard share the verified read expression. Its
      // root is already scheduled in this RHS; recording the guard must not
      // evaluate the live binding twice. Scope/catch-copy checks above still
      // apply to both original throwing sites.
      // The verified literal operand keeps its owner inside the decision's
      // RHS, just as it does in a linear block. It must not become a root.
      const bool nested_literal = placement.kind == EvaluationKind::kNestedLiteral &&
          placement.consumer && placement.consumer == NestedLiteralUse(evaluation_, id);
      // A phi operand belongs to its original edge expression. Record its
      // syntax here as in a linear block and let the edge owner evaluate it.
      if (!nested_literal && !OwnedExpressionPrefix(id) && placement.kind != EvaluationKind::kInline &&
          placement.kind != EvaluationKind::kPhiInput &&
          !UseSiteSnapshot(id) && placement.kind != EvaluationKind::kModuleGuard) {
        // A lowered root may be sequenced for its effects without offering
        // a value to the operand schedule. Its result is discarded here.
        Require(exceptions_ && placement.kind == EvaluationKind::kRoot &&
            !forest_.Initialization(id) && !IsReceiverGuard(tree_, id) &&
            !analysis::IsValueOperation<analysis::ValueReturn>(op.operation) &&
            !analysis::IsValueOperation<analysis::ValueThrow>(op.operation), Error::kOwnership);
        PushSyntax(decision_roots_, RootExpression(id, *expression));
      }
      tree_.operations.push_back({id, *expression});
    }
  }
  // Native operands keep their own execution domain. Rewrite owned expression
  // edges, and leave original operation identities for independent verification.
  void EmbedExpressionStages() {
    if (!exceptions_ || forest_.throw_assignments.empty() ||
        (logicals_.empty() && field_prefixes_ == 0 && !has_close_field_tails_)) return;
    const auto size = tree_.expressions.size();
    enum class Selection : std::uint8_t { kOutside, kSelected, kStaged };
    std::vector<Selection> selected;
    std::vector<std::optional<ExprId>> replacements;
    if (!logicals_.empty()) {
      std::vector<std::uint8_t> expanded;
      std::vector<ExprId> pending;
      Grow(selected, size); selected.resize(size);
      Grow(expanded, size); expanded.resize(size);
      Grow(pending, size);
      const auto admit = [&](ExprId id) { Require(id.value < size, Error::kOwnership);
        if (selected[id.value] == Selection::kOutside) {
          selected[id.value] = Selection::kSelected;
          pending.push_back(id);
        } };
      for (const auto& region : logicals_) {
        if (const auto expression = forest_.operations[region.branch.value]; expression && !expanded[expression->value]) {
          expanded[expression->value] = 1;
          VisitExpressionChildren(tree_, tree_.expressions[expression->value].expression, admit);
        }
      }
      for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto expression = pending[i]; if (expanded[expression.value]) continue;
        expanded[expression.value] = 1;
        VisitExpressionChildren(tree_, tree_.expressions[expression.value].expression, admit);
      }
    }
    std::vector<std::uint8_t> composed;
    if (has_inline_literal_stages_) {
      // Only an enclosed literal can put its standalone save between a
      // shared prefix and the composed expression that prefix protects.
      // Walk already published syntax once, borrowing its actual child edges.
      std::vector<ExprId> pending;
      Grow(composed, size); composed.resize(size);
      Grow(pending, size);
      const auto admit = [&](ExprId id) {
        Require(id.value < size, Error::kOwnership);
        if (composed[id.value]) return;
        composed[id.value] = 1;
        pending.push_back(id);
      };
      for (const auto& stage : forest_.throws) {
        if (stage.placement.operation == stage.root ||
            !std::binary_search(evaluation_.phase_compositions.begin(), evaluation_.phase_compositions.end(), stage.root))
          continue;
        const auto root = forest_.operations[stage.root.value];
        Require(root.has_value(), Error::kOwnership);
        VisitExpressionChildren(tree_, tree_.expressions[root->value].expression, admit);
      }
      for (std::size_t i = 0; i < pending.size(); ++i)
        VisitExpressionChildren(tree_, tree_.expressions[pending[i].value].expression, admit);
    }
    std::vector<std::uint8_t> field_operands;
    if (has_inline_close_operand_) {
      // Folded fields run as part of the allocation rather than as their own
      // statements. Follow the emitted operands, including ordinary inline
      // expressions the literal plan did not move directly.
      std::vector<ExprId> pending;
      Grow(field_operands, size); field_operands.resize(size);
      Grow(pending, size);
      const auto admit = [&](ExprId id) {
        Require(id.value < size, Error::kOwnership);
        if (field_operands[id.value]) return;
        field_operands[id.value] = 1;
        pending.push_back(id);
      };
      for (const auto property : forest_.initializers) {
        if (!property) continue;
        const auto& field = tree_.properties[property->value];
        if (field.computed_key) admit(*field.computed_key);
        admit(field.value);
      }
      for (std::size_t i = 0; i < pending.size(); ++i)
        VisitExpressionChildren(tree_, tree_.expressions[pending[i].value].expression, admit);
    }
    struct MemberStage { ExprId member, first, last; };
    std::vector<MemberStage> member_stages;
    std::vector<const PhaseSelectionOperand*> selection_stages;
    std::size_t trailing_nodes = 0;
    for (const auto& selected : evaluation_.phase_selections) {
      if (!selected.HasOperandStage()) continue;
      if (selection_stages.empty()) {
        Grow(selection_stages, graph_.ops.size()); selection_stages.resize(graph_.ops.size());
      }
      const auto operation = selected.Consumer();
      Require(!selection_stages[operation.value], Error::kOwnership);
      selection_stages[operation.value] = &selected;
      trailing_nodes += 2 * selected.trailing.size();
    }
    const auto reference_base = [&](analysis::OpId operation, ExprId root) -> std::optional<ExprId> {
      const auto* member = std::get_if<MemberExpr>(&tree_.expressions[root.value].expression);
      const auto use = evaluation_.operations[operation.value].consumer;
      if (!member || member->lookup != analysis::PropertyLookup::kObject || !use) return {};
      const auto& input = graph_.uses[use->value];
      const auto* owner = std::get_if<analysis::OpId>(&input.owner);
      if (!owner || input.role != analysis::OperandRole::kCallee) return {};
      const auto call = forest_.operations[owner->value];
      const auto* syntax = call ? std::get_if<CallExpr>(&tree_.expressions[call->value].expression) : nullptr;
      if (!syntax || syntax->reference != CallReference::kMember || syntax->callee != root) return {};
      return member->base;
    };
    Grow(embedded_stage_entries_, graph_.ops.size()); embedded_stage_entries_.resize(graph_.ops.size());
    const auto added = forest_.throw_assignments.size() + trailing_nodes +
        (selection_stages.empty() ? 0 : 2 * forest_.throws.size()) + 3 * field_snapshots_;
    Require(added <= std::numeric_limits<std::uint32_t>::max() - size, Error::kResourceLimit);
    // Keep the concrete staged operands address-stable while appending
    // their assignments and sequence links below.
    Require(GrowSyntax(tree_.expressions, added), Error::kResourceLimit);
    std::vector<ExprId> field_prefixes;
    std::vector<std::size_t> field_tails;
    if (field_snapshots_) Grow(field_prefixes, field_prefixes_);
    // The forest publishes only writes that require syntax. The exception
    // proof independently retains native-consumed and result-saved coverage.
    for (std::size_t index = 0; index < forest_.throws.size(); ++index) {
      const auto& range = forest_.throws[index];
      const auto entry = range.placement.operation;
      const auto operation = range.root;
      const auto root = forest_.operations[operation.value];
      const auto* tail = selection_stages.empty() ? nullptr : selection_stages[operation.value];
      if (tail) {
        Require(root && range.count && entry == operation, Error::kOwnership);
        auto& syntax = tree_.expressions[root->value].expression;
        const auto& op = graph_.ops[operation.value];
        const auto condition = forest_.operations[tail->branch.value];
        Require(tail->input && condition, Error::kOwnership);
        ExprId* operand = nullptr;
        if (const auto* reference = tail->StagedCall(); reference && reference->call == operation) {
          const auto* call = std::get_if<CallExpr>(&syntax);
          Require(call && call->reference == CallReference::kMember && !call->array_arguments &&
              call->arguments.count == std::get<analysis::ValueInvoke>(op.operation).arguments, Error::kOwnership);
          const auto first = op.first_use.value + op.use_count - call->arguments.count;
          Require(tail->input->value >= first && tail->input->value - first < call->arguments.count, Error::kOwnership);
          operand = &tree_.arguments[call->arguments.first + (tail->input->value - first)];
        } else {
          VisitExpressionChildren(tree_, syntax, [&](ExprId& child) {
            if (child != *condition) return;
            Require(!operand, Error::kOwnership);
            operand = &child;
          });
        }
        Require(operand && *operand == condition, Error::kOwnership);
        const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[tail->value.value]);
        Require(symbol, Error::kBinding);
        const TreeOriginId origin{graph_.ops[operation.value].origin.value};
        auto result = AddExpression(SymbolExpr{*symbol}, origin);
        for (auto i = range.count; i != 0; --i) {
          result = AddExpression(SequenceExpr{forest_.throw_assignments[range.first + i - 1], result}, origin);
        }
        for (auto i = tail->trailing.size(); i != 0; --i) {
          const auto id = tail->trailing[i - 1];
          Require(forest_.operations[id.value].has_value(), Error::kOwnership);
          const auto root = RootExpression(id, *forest_.operations[id.value]);
          result = AddExpression(SequenceExpr{root, result}, origin);
        }
        *operand = AddExpression(SequenceExpr{*condition, result}, origin);
        embedded_stage_entries_[entry.value] = 1;
        continue;
      }
      const auto field = forest_.Initializer(operation);
      if (field && PlainFieldValue(*field) && LocalCloseStage(range)) continue;
      if (field && entry == operation && PlainFieldValue(*field) && root &&
          !selected.empty() && selected[root->value] == Selection::kStaged) {
        // The selected RHS already has a save for its own throw. Keep the
        // definition's local save after the RHS completes.
        const auto& groups = evaluation_.exception_emission.entries;
        if (groups.empty() || !groups[entry.value]) {
          Require(range.count != 0, Error::kOwnership);
          PushSyntax(field_tails, index);
          continue;
        }
      }
      const auto property = entry != operation && field && PlainFieldValue(*field) ? field : std::nullopt;
      const bool local_operand = root && InlineCloseStage(range) &&
          (evaluation_.operations[operation.value].kind == EvaluationKind::kNestedLiteral ||
           (!field_operands.empty() && field_operands[root->value]));
      const bool operand = root && !field && (local_operand ||
          (!composed.empty() && composed[root->value] && InlineLiteralStage(range)));
      if (!root || (!property && !operand && (selected.empty() || selected[root->value] == Selection::kOutside))) continue;
      Require(range.count != 0, Error::kOwnership);
      if (!selected.empty() && !operand) {
        Require(selected[root->value] != Selection::kStaged, Error::kOwnership);
        selected[root->value] = Selection::kStaged;
      }
      const auto base = reference_base(operation, *root);
      ExprId* field_entry = nullptr;
      if (property) {
        auto& field = tree_.properties[property->value];
        Require(field.value == root, Error::kOwnership);
        // Evaluating the key expression precedes the value even when the
        // VM defers key coercion. The shared save protects both operands.
        field_entry = field.computed_key ? &*field.computed_key : &field.value;
      }
      auto expression = field_entry ? *field_entry : base.value_or(*root);
      const ExprId last{static_cast<std::uint32_t>(tree_.expressions.size())};
      for (auto i = range.count; i != 0; --i) {
        const ExprId next{static_cast<std::uint32_t>(tree_.expressions.size())};
        PushSyntax(tree_.expressions, {SequenceExpr{forest_.throw_assignments[range.first + i - 1], expression},
            TreeOriginId{graph_.ops[operation.value].origin.value}}); expression = next;
      }
      if (field_entry) {
        *field_entry = expression;
        if (field_snapshots_) field_prefixes.push_back(expression);
      } else if (base) {
        if (member_stages.empty()) Grow(member_stages, forest_.throws.size());
        member_stages.push_back({*root, expression, last});
      } else {
        if (replacements.empty()) {
          Grow(replacements, size); replacements.resize(size);
        }
        Require(!replacements[root->value], Error::kOwnership);
        replacements[root->value] = expression;
        if (operand && field_snapshots_) field_prefixes.push_back(expression);
      }
      embedded_stage_entries_[entry.value] = 1;
    }
    for (std::size_t i = 0; i < replacements.size(); ++i) {
      VisitExpressionChildren(tree_, tree_.expressions[i].expression, [&](ExprId& child) {
        if (child.value < size && replacements[child.value]) child = *replacements[child.value];
      });
    }
    // A comma before the member would turn the callee Reference into a
    // value. The base starts the same evaluation and preserves the receiver.
    for (const auto& stage : member_stages) {
      auto& member = std::get<MemberExpr>(tree_.expressions[stage.member.value].expression);
      std::get<SequenceExpr>(tree_.expressions[stage.last.value].expression).right = member.base;
      member.base = stage.first;
    }
    EmbedFieldStageTails(field_prefixes, field_tails);
  }
  void EmbedFieldStageTails(std::span<const ExprId> prefixes, std::vector<std::size_t>& tails) {
    if (prefixes.empty() && !has_close_field_tails_ && tails.empty()) return;
    // A moved save inside the RHS can replace the catch slot before the
    // field itself executes. Keep the original standalone schedule when
    // the RHS contains no such save. Walk existing syntax edges once and
    // memoize subtrees shared by nested definitions.
    enum class Save : std::uint8_t { kUnseen, kVisiting, kAbsent, kPresent };
    std::vector<Save> contains;
    if (!prefixes.empty()) {
      Grow(contains, tree_.expressions.size()); contains.resize(tree_.expressions.size());
    }
    for (const auto prefix : prefixes) { contains[prefix.value] = Save::kPresent; }
    std::vector<ExprId> work;
    const auto has_save = [&](ExprId root) {
      auto push = [&](ExprId id) {
        if (work.size() == work.capacity()) Grow(work, std::max(std::size_t{1}, 2 * work.size()));
        work.push_back(id);
      };
      push(root);
      while (!work.empty()) {
        const auto expression = work.back();
        auto& state = contains[expression.value];
        if (state == Save::kUnseen) {
          state = Save::kVisiting;
          VisitExpressionChildren(tree_, tree_.expressions[expression.value].expression, [&](ExprId child) {
            Require(contains[child.value] != Save::kVisiting, Error::kOwnership);
            if (contains[child.value] == Save::kUnseen) push(child);
          });
          continue;
        }
        if (state == Save::kVisiting) {
          state = Save::kAbsent;
          VisitExpressionChildren(tree_, tree_.expressions[expression.value].expression, [&](ExprId child) {
            if (contains[child.value] == Save::kPresent) state = Save::kPresent;
          });
        }
        work.pop_back();
      }
      return contains[root.value] == Save::kPresent;
    };
    const auto stages = !prefixes.empty() || has_close_field_tails_ ? forest_.throws.size() : 0;
    if (stages) Grow(tails, field_snapshots_);
    const auto selected_tails = tails.size();
    std::size_t next_selected = 0;
    for (std::size_t i = 0; i < stages; ++i) {
      if (next_selected < selected_tails && tails[next_selected] == i) {
        ++next_selected;
        continue;
      }
      const auto& range = forest_.throws[i];
      const auto operation = range.root;
      if (range.placement.operation != operation || embedded_stage_entries_[operation.value]) continue;
      const auto property = forest_.Initializer(operation);
      if (!property || !PlainFieldValue(*property)) continue;
      // A folded field's save belongs after its key and value, at the
      // operation's own throw boundary even if the RHS has no other saves.
      if (LocalCloseStage(range)) { tails.push_back(i); continue; }
      const auto& groups = evaluation_.exception_emission.entries;
      // A shared group's other throw ports still need their own position
      // proof. This tail holds the copy for the definition's original port.
      if (!groups.empty() && groups[operation.value]) continue;
      if (!prefixes.empty() && has_save(tree_.properties[property->value].value)) tails.push_back(i);
    }
    for (const auto index : tails) {
      const auto& range = forest_.throws[index];
      const auto operation = range.root;
      const auto origin = TreeOriginId{graph_.ops[operation.value].origin.value};
      const auto property = *forest_.Initializer(operation);
      auto& field = tree_.properties[property.value];
      const SymbolId symbol{static_cast<std::uint32_t>(tree_.symbols.size())};
      tree_.symbols.push_back({kBodyScope, SyntheticName(u"field", symbol.value),
          BindingKind::kCompilerTemporary, DeclarationKind::kLet,
          NameEvidence::kSynthesized, TemporaryReason::kFieldSnapshot});
      auto result = AddExpression(SymbolExpr{symbol}, origin);
      for (auto i = range.count; i != 0; --i) {
        result = AddExpression(SequenceExpr{forest_.throw_assignments[range.first + i - 1], result}, origin);
      }
      const auto saved = AddExpression(AssignmentExpr{SymbolTarget{symbol}, field.value}, origin);
      field.value = AddExpression(SequenceExpr{saved, result}, origin);
      embedded_stage_entries_[operation.value] = 1;
    }
  }
  void EmitAssignments(const std::vector<ExprId>& roots, std::uint32_t first,
                       std::uint32_t count, std::size_t draft) {
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto expression = roots[first + i];
      Append(draft, Statement(ExpressionStmt{expression}, tree_.expressions[expression.value].origin));
    }
  }
  void RequireDecision(bool condition, DecisionPrefixError reason, Error error = Error::kControl) const {
    if (condition) return;
    witness_.decision_prefix = reason;
    if (!witness_.prefix_event) witness_.prefix_event = witness_.location;
    Require(false, error, TreeObligation::kDecisionPrefix);
  }
  const SelectionRegion* DecisionSelection(const ControlNode& node) const {
    // A checked selected value already owns both arms and their phi edges.
    // Its join is the continuation; it is not a second statement branch.
    // A retained selection keeps its phi assignment, consumed as one
    // conditional prefix expression at Commit; it never becomes a fused value.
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
  void RequireDecisionContinuation(const ControlNode& node) const {
    witness_.location = At(node);
    witness_.prefix_event = At(node);
    if (std::holds_alternative<std::monostate>(node.synthetic) && SourceBlock(node).value < graph_.blocks.size()) {
      const auto& block = graph_.blocks[SourceBlock(node).value];
      std::optional<analysis::OpId> event;
      if (exceptions_) event = graph_.phases[SourceBlock(node).value].operation;
      else if (block.op_count) event = analysis::OpId{block.first_op.value + block.op_count - 1};
      if (event) {
        witness_.prefix_event = At(*event);
        witness_.placement = evaluation_.operations[event->value].kind;
      }
    }
    const bool selected = DecisionSelection(node) != nullptr;
    RequireDecision(!node.arms || selected, DecisionPrefixError::kPrefixArms);
    RequireDecision(!node.decision || selected, DecisionPrefixError::kPrefixDecision);
    RequireDecision(node.next.has_value(), DecisionPrefixError::kPrefixEnd);
  }
  analysis::WorkBlockId SourceBlock(const ControlNode& node) const {
    if(!exceptions_ || !evaluation_.for_of)return node.block;
    const auto index=static_cast<std::size_t>(&node-control_.nodes.data());
    Require(index<exceptions_->control.units.size(),Error::kControl);
    const auto* phase=std::get_if<PhaseControlUnit>(&exceptions_->control.units[index]);
    Require(phase!=nullptr,Error::kControl);return phase->block;
  }
  const analysis::WorkBlock& DecisionBlock(const ControlNode& node) const {
    WitnessScope witness(*this, TreeObligation::kDecisionPrefix, At(node));
    RequireDecision(std::holds_alternative<std::monostate>(node.synthetic), DecisionPrefixError::kSyntheticNode);
    if (exceptions_) {
      const auto index = static_cast<std::size_t>(&node - control_.nodes.data());
      RequireDecision(index < exceptions_->control.units.size(), DecisionPrefixError::kControlUnit);
      const auto* phase = std::get_if<PhaseControlUnit>(&exceptions_->control.units[index]);
      RequireDecision(phase && phase->block == SourceBlock(node), DecisionPrefixError::kPhaseUnit);
    }
    RequireDecision(SourceBlock(node).value < graph_.blocks.size(), DecisionPrefixError::kBlock);
    return graph_.blocks[SourceBlock(node).value];
  }
  analysis::OpId DecisionPredicate(const ControlNode& node) const {
    WitnessScope witness(*this, TreeObligation::kDecisionPrefix, At(node));
    const auto& block = DecisionBlock(node);
    if (exceptions_) {
      const auto& phase = graph_.phases[SourceBlock(node).value];
      if (phase.operation) witness_.prefix_event = At(*phase.operation);
      RequireDecision(phase.phase == analysis::ExceptionPhase::kCommit && phase.operation &&
          analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[phase.operation->value].operation), DecisionPrefixError::kCommitPredicate);
      return *phase.operation;
    }
    RequireDecision(block.op_count != 0, DecisionPrefixError::kEmptyPredicate);
    const analysis::OpId op{block.first_op.value + block.op_count - 1};
    witness_.prefix_event = At(op);
    RequireDecision(analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[op.value].operation), DecisionPrefixError::kBranchPredicate);
    return op;
  }
  void OrientBranches() {
    WitnessScope witness(*this, TreeObligation::kDecisionPrefix, {});
    Grow(branch_polarity_, graph_.ops.size()); branch_polarity_.resize(graph_.ops.size());
    std::vector<std::uint8_t> copied;
    Grow(copied, graph_.edges.size()); copied.resize(graph_.edges.size());
    if (evaluation_.phis) for (const auto& bundle : evaluation_.phis->bundles) {
      if (const auto* edge = std::get_if<analysis::EdgeId>(&bundle.incoming)) {
        RequireDecision(edge->value < copied.size(), DecisionPrefixError::kCopyIndex);
        // Normal copies include the loop-carried step even when all
        // parallel phi moves coalesce. The omitted arm must own neither.
        if (!bundle.schedule.steps.empty() ||
            (iteration_ && iteration_->step_stages.At(*edge).count) ||
            (enumeration_ && enumeration_->step_stages.At(*edge).count))
          copied[edge->value] = 1;
      }
    }
    for (const auto& node : control_.nodes) {
      if(control_.switches && std::holds_alternative<std::monostate>(node.synthetic) && node.block.value<control_.switches->blocks.size()) {
        const auto owner=control_.switches->blocks[node.block.value];
        if(owner && owner->Dispatch())continue;
      }
      if (node.decision) {
        const auto orient = [&](const ControlNode& condition, bool taken) {
          const auto branch = DecisionPredicate(condition);
          branch_polarity_[branch.value] = taken ? BranchPolarity::kTaken : BranchPolarity::kFallthrough;
        };
        orient(node, !node.decision->evaluate_on_taken);
        const auto predicate = node.decision->predicate.value_or(node.decision->evaluate);
        orient(control_.nodes[predicate.value], node.decision->shared_on_taken);
      } else if (node.arms && !node.arms->taken && node.arms->fallthrough) {
        // In phased control the branch lives in its Commit block. Orient only
        // the two normal successor arms; catch edges stay at the throwing op.
        const auto branch = DecisionPredicate(node);
        const auto& block = DecisionBlock(node);
        if (copied[block.first_edge.value] || (!logical_branches_.empty() && logical_branches_[branch.value])) continue;
        branch_polarity_[branch.value] = BranchPolarity::kFallthrough;
      }
    }
    for (const auto& region : logicals_) {
      if (!region.HasSharedInputs()) continue;
      // The selection owns the scalar predicates even when ordinary control
      // represents them as nested arms ending at the common join.
      for (const auto& condition : region.conditions) {
        branch_polarity_[condition.branch.value] = condition.shared_on_taken
            ? BranchPolarity::kTaken : BranchPolarity::kFallthrough;
      }
    }
    if(control_.switches)for(const auto& clause:control_.switches->clauses)if(clause.test) {
      const auto& test=*clause.test;
      branch_polarity_[test.branch.value]=test.match==graph_.blocks[test.block.value].first_edge?BranchPolarity::kTaken:BranchPolarity::kFallthrough;
    }
    ReleaseStorage(copied);
  }
  bool DecisionStatements(const ControlNode& root) {
    WitnessScope witness(*this, TreeObligation::kDecisionPrefix, At(root));
    // Select a representation from the common evaluation placements. Statement
    // roots and lexical declarations retain their conditional statement scope.
    // No opcode/layout admission; expression/anchor placement stays shared.
    if (!decision_declarations_.empty() && decision_declarations_[root.block.value]) return true;
    const bool has_array_pattern = exceptions_ && !exceptions_->input.flow.patterns.empty();
    const auto* iteration_steps = iteration_ && !iteration_->step_stages.edges.empty()
        ? &iteration_->step_stages : nullptr;
    const auto* enumeration_steps = enumeration_ && !enumeration_->step_stages.edges.empty()
        ? &enumeration_->step_stages : nullptr;
    const auto* part = &root;
    for (;;) {
      // A throw from the next implicit step must see the write from this
      // exact repeat edge. Keep the edge program with its taken statement
      // path instead of joining the writes before retesting a Boolean result.
      if (iteration_steps || enumeration_steps) {
        const auto first = DecisionBlock(*part).first_edge;
        const auto second = analysis::EdgeId{first.value + 1};
        const auto writes = [&](const LoopStepStages* steps) {
          return steps && (steps->At(first).count || steps->At(second).count);
        };
        if (writes(iteration_steps) || writes(enumeration_steps)) return true;
      }
      if (!part->decision) return false;
      auto next = part->decision->evaluate;
      const auto predicate = part->decision->predicate.value_or(next);
      if (part->decision->declaration) return true;
      if (exceptions_ && part->decision->prefix == DecisionPrefix::kLinear && !has_array_pattern) {
        part = &control_.nodes[predicate.value];
        continue;
      }
      while (true) {
        if (next != predicate && DecisionStatementRegion(control_, next, part->decision->prefix,
            exceptions_, [&](const ControlNode& node) { return DecisionSelection(node); })) return true;
        const auto& node = control_.nodes[next.value];
        if (exceptions_) {
          if (next == predicate) break;
          if (has_array_pattern) {
            // Destructuring owns a statement surface across its certified
            // acquisition, element reads and close. A comma prefix cannot
            // publish any one of those private operations.
            const auto& block = DecisionBlock(node);
            for (std::uint32_t i = 0; i < block.op_count; ++i) {
              const auto operation = block.first_op.value + i;
              const auto expression = forest_.operations[operation];
              if (evaluation_.operations[operation].kind == EvaluationKind::kRoot && expression &&
                  GrammarCategory(tree_.expressions[expression->value].expression) ==
                      ExpressionGrammarCategory::kArrayPatternProtocol) return true;
            }
          }
          RequireDecisionContinuation(node);
          next = *node.next;
          continue;
        }
        const auto& block = DecisionBlock(node);
        // A retained selection owns a real phi assignment. Keep that complete
        // event at its conditional statement point, just as other prefix roots;
        // do not fuse its multiple observations or replay its selected arm.
        const auto* selected = DecisionSelection(node);
        if (selected && evaluation_.operations[selected->branch.value].kind == EvaluationKind::kRoot)
          return true;
        for (std::uint32_t i = 0; i < block.op_count; ++i) {
          const auto id = block.first_op.value + i;
          if (graph_.ops[id].life == analysis::ValueLife::kLive &&
              (evaluation_.operations[id].kind == EvaluationKind::kRoot ||
               evaluation_.operations[id].kind == EvaluationKind::kEnvironment) &&
              !analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[id].operation) &&
              !analysis::IsValueOperation<analysis::ValueJump>(graph_.ops[id].operation)) return true;
        }
        if (next == predicate) break;
        RequireDecisionContinuation(node);
        next = *node.next;
      }
      part = &control_.nodes[predicate.value];
    }
  }
  ExprId AddExpression(TreeExpression expression, TreeOriginId origin) {
    const ExprId id{static_cast<std::uint32_t>(tree_.expressions.size())};
    PushSyntax(tree_.expressions, {std::move(expression), origin});
    return id;
  }
  std::size_t DecisionScopeBlock(std::size_t enclosing, TreeOriginId at, bool inherit = false) {
    const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
    PushSyntax(tree_.scopes, {ScopeKind::kBlock, drafts_[enclosing].scope});
    return Block(scope, at, inherit ? std::optional{drafts_[enclosing].activation} : std::nullopt);
  }
  void EmitStatementDecision(analysis::OpId op, const ControlNode& root, std::size_t parent) {
    WitnessScope witness(*this, TreeObligation::kDecisionPrefix, At(op));
    const TreeOriginId origin{graph_.ops[op.value].origin.value};
    const auto wrapper = DecisionScopeBlock(parent, origin);
    const auto gates = DecisionScopeBlock(wrapper, origin, true);
    Append(wrapper, drafts_[gates].statement);

    EmitGates(wrapper, gates, &root, op, root.arms->taken.has_value(), true);
    const auto& first = DecisionBlock(root);
    const auto shared = root.arms->taken ? root.arms->taken : root.arms->fallthrough;
    const auto body = Arm(wrapper, origin, shared,
        analysis::EdgeId{first.first_edge.value + (root.arms->taken ? 0U : 1U)}, false);
    Append(wrapper, drafts_[body].statement);
    Append(parent, drafts_[wrapper].statement);
    tree_.operations.push_back({op, drafts_[wrapper].statement});
  }
  struct GateResume {
    std::size_t pending, wrapper, gates;
    ControlId predicate;
    bool selected_taken;
  };
  void EmitGates(std::size_t wrapper, std::size_t gates, const ControlNode* part,
                 analysis::OpId branch, bool selected_taken, bool first_gate) {
    // The shared arm follows a local break out of the predicate chain. The
    // fallback skips that arm. Each predicate publishes the original edge
    // copies on its own route, before either a prefix or a transfer executes.
    for (;;) {
      WitnessScope predicate_witness(*this, TreeObligation::kDecisionPrefix, At(branch));
      const auto& block = DecisionBlock(*part);
      const TreeOriginId here{graph_.ops[branch.value].origin.value};
      RequireDecision(forest_.operations[branch.value].has_value(), DecisionPrefixError::kStatementExpression, Error::kOwnership);
      // A suspended region resumes directly at this gate. Place its original
      // predicate block here on both resume and ordinary fallthrough. Phased
      // control has already emitted the Before operations before Commit.
      if (!first_gate) {
        if (exceptions_) tree_.operations.push_back({branch, *forest_.operations[branch.value]});
        else EmitBlock(*part, gates, true);
      }
      const auto selected = DecisionScopeBlock(gates, here);
      const analysis::EdgeId accepted{block.first_edge.value + (selected_taken ? 0U : 1U)};
      const analysis::EdgeId rejected{block.first_edge.value + (selected_taken ? 1U : 0U)};
      EmitEdge(accepted, selected);
      Append(selected, Statement(BreakStmt{drafts_[gates].statement}, here));
      Append(gates, Statement(IfStmt{*forest_.operations[branch.value], drafts_[selected].statement, {}}, here));
      EmitEdge(rejected, gates);
      if (!part->decision) {
        const auto fallback = selected_taken ? part->arms->fallthrough : part->arms->taken;
        if (fallback) {
          const auto arm = Arm(gates, here, fallback, rejected, false);
          Append(gates, drafts_[arm].statement);
        }
        Append(gates, Statement(BreakStmt{drafts_[wrapper].statement}, here));
        break;
      }

      auto next = part->decision->evaluate;
      const auto predicate = part->decision->predicate.value_or(next);
      while (next != predicate) {
        const auto& linear = control_.nodes[next.value];
        if (DecisionStatementRegion(control_, next, part->decision->prefix, exceptions_,
            [&](const ControlNode& node) { return DecisionSelection(node); })) {
          if (!evaluation_.cells || evaluation_.cells->deferred.empty()) {
            const auto prefix = DecisionScopeBlock(gates, here, true);
            Append(gates, drafts_[prefix].statement);
            PushSyntax(tasks_, {next, prefix, predicate});
            break;
          }
          // The region and the miss continuation share a lexical scope
          // (see BuildPhasedCellLifetimes). Finish the prefix before emitting
          // the next gate, including its boundary anchors and edge copies.
          PushSyntax(gate_resumes_, {tasks_.size(), wrapper, gates, predicate,
                                     part->decision->shared_on_taken});
          PushSyntax(tasks_, {next, gates, predicate});
          return;
        }
        RequireDecisionContinuation(linear);
        if (exceptions_) EmitExceptionUnit(next, gates);
        else EmitBlock(linear, gates);
        next = *linear.next;
      }
      first_gate = false;
      selected_taken = part->decision->shared_on_taken;
      part = &control_.nodes[predicate.value];
      branch = DecisionPredicate(*part);
    }

  }
  bool DecisionCopies(const analysis::WorkBlock& block) const {
    return HasCopies(block.first_edge) || HasCopies(analysis::EdgeId{block.first_edge.value + 1});
  }
  // A predicate is evaluated once. Its conditional arms own the original
  // parallel-copy schedules before returning the oriented Boolean outcome.
  // Never put these copies in the shared body: different short-circuit paths
  // can reach it with different phi inputs. No new source binding is needed.
  ExprId DecisionEdge(analysis::EdgeId edge, bool result, TreeOriginId origin) {
    ExprId expression{static_cast<std::uint32_t>(tree_.expressions.size())};
    PushSyntax(tree_.expressions, {TreeLiteral{BooleanLiteral{result}}, origin});
    if (!edge_ranges_.empty() && edge_ranges_[edge.value]) {
      const auto& range = forest_.edges[*edge_ranges_[edge.value]];
      for (std::size_t i = range.count; i; --i) {
        const ExprId next{static_cast<std::uint32_t>(tree_.expressions.size())};
        PushSyntax(tree_.expressions, {SequenceExpr{forest_.edge_assignments[range.first + i - 1], expression}, origin});
        expression = next;
      }
    }
    return expression;
  }
  ExprId DecisionEdges(const analysis::WorkBlock& block, ExprId condition, bool taken, TreeOriginId origin) {
    if (!DecisionCopies(block)) return condition;
    const auto yes = DecisionEdge(analysis::EdgeId{block.first_edge.value + (taken ? 0U : 1U)}, true, origin);
    const auto no = DecisionEdge(analysis::EdgeId{block.first_edge.value + (taken ? 1U : 0U)}, false, origin);
    const ExprId result{static_cast<std::uint32_t>(tree_.expressions.size())};
    PushSyntax(tree_.expressions, {ConditionalExpr{condition, yes, no}, origin});
    return result;
  }
  ExprId FoldDecision(TreeLogical operation, std::size_t start = 0) {
    auto condition = decision_path_.back().condition;
    Require(GrowSyntax(tree_.expressions, decision_path_.size() - start - 1), Error::kResourceLimit);
    for (std::size_t i = decision_path_.size() - 1; i != start; --i) {
      const auto left = decision_path_[i - 1];
      const ExprId combined{static_cast<std::uint32_t>(tree_.expressions.size())};
      PushSyntax(tree_.expressions, {LogicalExpr{operation, left.condition, condition},
          TreeOriginId{graph_.ops[left.branch.value].origin.value}});
      condition = combined;
    }
    return condition;
  }

  // Follow an already verified disjunction to its final miss without
  // allocating an expression or changing its original transfer ownership.
  std::optional<analysis::WorkBlockId> GuardExit(DecisionEnd end) const {
    while (end.last->decision) {
      const auto& step = *end.last->decision;
      end = {&control_.nodes[step.predicate.value_or(step.evaluate).value], step.shared_on_taken};
    }
    if (end.Fallback()) return {};
    const auto& block = DecisionBlock(*end.last);
    if (block.edge_count != 2) return {};
    return graph_.edges[block.first_edge.value + (end.taken ? 1U : 0U)].target;
  }

  // A strict null/undefined comparison on a reference may start an
  // optional receiver or fallback. Leave its statement boundary intact
  // until the nullish pass can prove reference identity and call scope.
  bool MayGuardReference(ExprId condition) const {
    const auto test = InspectStrictPredicate(tree_, condition);
    if (!test) return false;
    const auto possible = [&](ExprId value, ExprId constant) {
      const auto* literal = std::get_if<TreeLiteral>(&tree_.expressions[constant.value].expression);
      if (!literal || (!std::holds_alternative<NullLiteral>(*literal) &&
                       !std::holds_alternative<UndefinedLiteral>(*literal))) return false;
      const auto& expr = tree_.expressions[value.value].expression;
      return std::holds_alternative<SymbolExpr>(expr) || std::holds_alternative<ThisExpr>(expr) ||
             std::holds_alternative<AssignmentExpr>(expr);
    };
    const auto& pair = *test->operands;
    return possible(pair.left, pair.right) || possible(pair.right, pair.left);
  }

  // Use the checked control ownership before allocating any nested blocks.
  // Only already-inline operands can enter the RHS. No operation is cloned,
  // speculated, or moved across the branch that controls its execution.
  bool EmitGuardChain(analysis::OpId op, const ControlNode& root, std::size_t draft,
                      ExprId initial, DecisionEnd root_end) {
    if (exceptions_ || forest_.recovery_stop || !SupportsGuardChains(control_) || !GuardBody(root))
      return false;
    // A nested sequence can own a conjunction when it has a real
    // continuation in the same activation. Do not fold through a staged
    // decision wrapper or across the enclosing arm's completion.
    const auto& owner = drafts_[draft];
    const bool nested = owner.statement != tree_.body || control_.forward_regions;
    if (nested && (owner.activation != owner.scope || !root.next)) return false;
    if (MayGuardReference(initial)) return false;
    const auto& first = DecisionBlock(root);
    if (first.edge_count != 2 || DecisionCopies(first)) return false;
    const auto& candidate = control_.nodes[GuardBody(root)->value];
    if (candidate.next || !GuardBody(candidate)) return false;
    const auto stop = GuardExit(root_end);
    if (!stop) return false;
    if (nested) {
      const auto& join = control_.nodes[root.next->value];
      if (!std::holds_alternative<std::monostate>(join.synthetic) || join.block != *stop)
        return false;
    }
    const auto* part = &root;
    while (true) {
      const auto& next = control_.nodes[GuardBody(*part)->value];
      if (next.next || !GuardBody(next)) break;
      if (control_.forward_regions &&
          (!std::holds_alternative<std::monostate>(control_.nodes[GuardBody(next)->value].synthetic) ||
           forward_prefixes_[next.block.value].value_or(0))) break;
      const auto& block = DecisionBlock(next);
      if (block.edge_count != 2 || !block.op_count || DecisionCopies(block)) break;
      const analysis::OpId branch{block.first_op.value + block.op_count - 1};
      if (!analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[branch.value].operation) ||
          evaluation_.operations[branch.value].kind != EvaluationKind::kRoot ||
          (!logical_branches_.empty() && logical_branches_[branch.value]) ||
          FindLiteralFieldSelection(evaluation_, branch) || !forest_.operations[branch.value] ||
          MayGuardReference(*forest_.operations[branch.value])) break;
      auto i = block.first_op.value;
      while (i < branch.value && (graph_.ops[i].life != analysis::ValueLife::kLive ||
             evaluation_.operations[i].kind == EvaluationKind::kInline)) ++i;
      // Only walk a decision's miss path once its local evaluation is
      // eligible. A statement barrier keeps the whole original branch.
      if (i != branch.value || GuardExit({&next, next.arms->taken.has_value()}) != stop ||
          (next.decision && DecisionStatements(next))) break;
      if (part == &root) {
        decision_path_.clear();
        PushSyntax(decision_path_, {op, initial});
      }
      EmitBlock(next, draft, true);
      auto operand = *forest_.operations[branch.value];
      if (next.decision) {
        DecisionEnd end{};
        operand = EmitDecisionOperands(branch, next, draft, end);
        Require(!end.Fallback(), Error::kControl);
      }
      PushSyntax(decision_path_, {branch, operand});
      part = &next;
    }
    if (part == &root) return false;
    const auto folded = nested ? static_cast<std::uint32_t>(decision_path_.size() - 1) : 0U;
    const auto condition = FoldDecision(TreeLogical::kAnd);
    const TreeOriginId origin{graph_.ops[op.value].origin.value};
    const auto& last = DecisionBlock(*part);
    const analysis::EdgeId edge{last.first_edge.value + (part->arms->taken ? 0U : 1U)};
    const auto body = Arm(draft, origin, GuardBody(*part), edge);
    const auto statement = Statement(IfStmt{condition, drafts_[body].statement, {}, folded}, origin);
    Append(draft, statement);
    tree_.operations.push_back({op, statement});
    return true;
  }

  ExprId EmitDecisionOperands(analysis::OpId op, const ControlNode& node, std::size_t draft,
                              DecisionEnd& end) {
    // The same arena path holds completed conjunction operands below start.
    const auto start = decision_path_.size();
    decision_roots_.clear();
    const auto* part = &node;
    bool selected_taken = node.arms->taken.has_value();
    while (true) {
      WitnessScope predicate_witness(*this, TreeObligation::kDecisionPrefix, At(*part));
      const auto& block = DecisionBlock(*part);
      const auto branch = DecisionPredicate(*part);
      witness_.location = At(branch);
      RequireDecision(forest_.operations[branch.value].has_value(), DecisionPrefixError::kPredicateExpression);

      if (part != &node) {
        // Evaluation owns expression/anchor/statement placement. Reuse the
        // same block consumer instead of admitting a second producer list for
        // shared decisions. Statement roots use staging above; anchors retain
        // original positions without replaying already-proved guards.
        if (!exceptions_) EmitBlock(*part, draft, true);
        else tree_.operations.push_back({branch, *forest_.operations[branch.value]});
      }
      auto condition = *forest_.operations[branch.value];
      condition = DecisionEdges(block, condition, selected_taken, TreeOriginId{graph_.ops[branch.value].origin.value});
      Require(GrowSyntax(tree_.expressions, decision_roots_.size()), Error::kResourceLimit);
      for (auto i = decision_roots_.size(); i != 0; --i) {
        const auto prefix = decision_roots_[i - 1];
        const ExprId combined{static_cast<std::uint32_t>(tree_.expressions.size())};
        PushSyntax(tree_.expressions, {SequenceExpr{prefix, condition}, TreeOriginId{graph_.ops[branch.value].origin.value}});
        condition = combined;
      }
      decision_roots_.clear(); PushSyntax(decision_path_, {branch, condition});
      if (!part->decision) break;
      const auto& decision = *part->decision;
      auto next = decision.evaluate;
      const auto predicate = decision.predicate.value_or(next);
      while (next != predicate) {
        const auto& linear = control_.nodes[next.value];
        const auto& path = DecisionBlock(linear);
        RequireDecisionContinuation(linear);
        for (std::uint8_t e = 0; !DecisionSelection(linear) && e < path.edge_count; ++e) {
          const analysis::EdgeId edge{path.first_edge.value + e};
          if (graph_.edges[edge.value].kind != analysis::FlowEdgeKind::kException)
            RequireNoCopies(edge);
        }
        // Keep retained roots in the conditional RHS, in original path order.
        // Native comma syntax preserves each snapshot's normal-completion write.
        if (!exceptions_) EmitBlock(linear, draft);
        else if (const auto* selection = DecisionSelection(linear)) {
          // The complete selection already owns its arm/copy events. Keep the
          // binding assignment in this conditional RHS, with its original catch.
          Require(exceptions_->ExpressionCatchScope(graph_, selection->branch) == exceptions_->ExpressionCatchScope(graph_, op),
              Error::kOwnership, TreeObligation::kCatchScope);
          EmitBranch(selection->branch, linear, path.first_edge, draft, true);
        } else EmitDecisionBlock(linear, draft, op);
        next = *linear.next;
      }
      selected_taken = decision.shared_on_taken;
      part = &control_.nodes[predicate.value];
    }
    end = {part, selected_taken};
    const auto condition = FoldDecision(TreeLogical::kOr, start);
    decision_path_.resize(start);
    return condition;
  }

  void EmitDecision(analysis::OpId op, const ControlNode& node, std::size_t draft) {
    WitnessScope witness(*this, TreeObligation::kDecisionPrefix, At(op));
    RequireDecision(node.decision && node.arms, DecisionPrefixError::kDecisionShape);
    if (DecisionStatements(node)) { EmitStatementDecision(op, node, draft); return; }
    decision_path_.clear();
    DecisionEnd end{};
    const auto condition = EmitDecisionOperands(op, node, draft, end);
    if (!end.Fallback() && EmitGuardChain(op, node, draft, condition, end)) return;
    const auto* part = end.last;
    const bool selected_taken = end.taken;
    const TreeOriginId origin{graph_.ops[op.value].origin.value};
    const auto shared = node.arms->taken ? node.arms->taken : node.arms->fallthrough;
    const auto& block = graph_.blocks[SourceBlock(node).value];
    const analysis::EdgeId edge{block.first_edge.value + (node.arms->taken ? 0U : 1U)};
    const auto body = Arm(draft, origin, shared, edge, !DecisionCopies(DecisionBlock(node)));
    std::optional<StmtId> alternate;
    const auto fallback = selected_taken ? part->arms->fallthrough : part->arms->taken;
    if (fallback) {
      const auto& last = DecisionBlock(*part);
      const auto branch = DecisionPredicate(*part);
      witness_.location = At(branch);
      const analysis::EdgeId fallback_edge{last.first_edge.value + (selected_taken ? 1U : 0U)};
      alternate = drafts_[Arm(draft, TreeOriginId{graph_.ops[branch.value].origin.value},
          fallback, fallback_edge, !DecisionCopies(last))].statement;
    }
    const auto statement = Statement(IfStmt{condition, drafts_[body].statement, alternate}, origin);
    Append(draft, statement); tree_.operations.push_back({op, statement});
  }
  void EmitBranch(analysis::OpId op, const ControlNode& node,
                  analysis::EdgeId first_edge, std::size_t draft, bool decision_prefix = false) {
    Require(node.arms.has_value(), Error::kControl);
    const TreeOriginId origin{graph_.ops[op.value].origin.value};
    const auto expression = forest_.operations[op.value];
    Require(expression.has_value(), Error::kOwnership);
    if (const auto* selection = FindLiteralFieldSelection(evaluation_, op)) {
      Require(!node.decision && node.next && SourceBlock(control_.nodes[node.next->value]) == selection->join,
          Error::kControl);
      std::size_t index = 0;
      for (auto at : {node.arms->taken, node.arms->fallthrough}) {
        const auto& arm = selection->arms[index++];
        Require(!HasCopies(arm.entry), Error::kOwnership);
        auto edge = arm.entry;
        while (at) {
          const auto& part = control_.nodes[at->value];
          const auto block = SourceBlock(part);
          const auto& row = graph_.blocks[block.value];
          Require(!part.arms && !part.decision && graph_.edges[edge.value].target == block &&
              row.edge_count == 1 && !HasCopies(row.first_edge), Error::kControl);
          EmitBlock(part, draft);
          edge = row.first_edge; at = part.next;
        }
        Require(edge == arm.exit, Error::kControl);
      }
      tree_.operations.push_back({op, *expression});
      return;
    }
    if (!logical_branches_.empty() && logical_branches_[op.value]) {
      const auto& logical = logicals_[*logical_branches_[op.value]];
      if (logical.parent || logical.prefix_parent) { tree_.operations.push_back({op, *expression}); return; }
      const auto schedule = [&](const SelectionRegion& selection) {
        for (const auto part : selection.condition_blocks) { EmitBlock(control_.nodes[part.value], draft, true); }
        for (const auto part : selection.prefix_regions) {
          const auto branch = DecisionPredicate(control_.nodes[part.value]);
          Require(logical_branches_[branch.value].has_value(), Error::kOwnership);
          const auto& prefix = logicals_[*logical_branches_[branch.value]];
          Require(prefix.prefix_parent == selection.branch &&
              evaluation_.operations[branch.value].kind == EvaluationKind::kLogicalValue, Error::kOwnership);
          selection_paths_.push_back({part, prefix.join, false});
        }
        if (selection.keep) selection_paths_.push_back({selection.keep_path, *selection.keep});
        if (selection.evaluate) selection_paths_.push_back({selection.evaluate_path, *selection.evaluate});
      };
      schedule(logical);
      while (!selection_paths_.empty()) {
        const auto path = selection_paths_.back(); selection_paths_.pop_back();
        if (!path.control) { EmitBlock(ControlNode{path.terminal, {}, {}, {}}, draft); continue; }
        const auto& part = control_.nodes[path.control->value];
        EmitBlock(part, draft);
        if (part.arms) {
          const auto branch = DecisionPredicate(part);
          if (FindLiteralFieldSelection(evaluation_, branch)) {
            Require(part.next.has_value(), Error::kControl);
            selection_paths_.push_back({part.next, path.terminal, path.include_terminal});
            continue;
          }
          // Phased predicates execute at Commit, whose operation range is
          // empty. Use the actual control adapter and retain one placement;
          // never infer a branch from the preceding physical operation.
          if (exceptions_) EmitBranch(branch, part, graph_.blocks[SourceBlock(part).value].first_edge, draft);
          Require(logical_branches_[branch.value].has_value(), Error::kOwnership);
          const auto& nested = logicals_[*logical_branches_[branch.value]];
          Require(nested.parent || nested.prefix_parent, Error::kOwnership); schedule(nested);
          if (part.next) {
            if (nested.forwarded || (nested.prefix_parent && path.include_terminal))
              selection_paths_.push_back({part.next, path.terminal, path.include_terminal});
            else Require((nested.parent || nested.prefix_parent) && SourceBlock(control_.nodes[part.next->value]) == nested.join, Error::kOwnership);
          }
        } else if (part.next) selection_paths_.push_back({part.next, path.terminal});
      }
      if (evaluation_.operations[op.value].kind == EvaluationKind::kLogicalValue || LiteralFieldPrefix(evaluation_,op)) {
        tree_.operations.push_back({op, *expression});
      } else if (decision_prefix) {
        PushSyntax(decision_roots_, *expression);
        tree_.operations.push_back({op, *expression});
      } else {
        const auto statement = Statement(ExpressionStmt{*expression}, origin);
        Append(draft, statement); tree_.operations.push_back({op, statement});
      }
      return;
    }
    Require(!decision_prefix, Error::kControl);
    if (node.decision) { EmitDecision(op, node, draft); return; }
    if (EmitGuardChain(op, node, draft, *expression, {&node, node.arms->taken.has_value()})) return;
    if (!branch_polarity_.empty() && branch_polarity_[op.value] == BranchPolarity::kFallthrough) {
      Require(!node.arms->taken && node.arms->fallthrough && !HasCopies(first_edge), Error::kControl);
      const auto body = Arm(draft, origin, node.arms->fallthrough, analysis::EdgeId{first_edge.value + 1});
      const auto statement = Statement(IfStmt{*expression, drafts_[body].statement, {}}, origin);
      Append(draft, statement); tree_.operations.push_back({op, statement}); return;
    }
    const auto taken = Arm(draft, origin, node.arms->taken, first_edge);
    const analysis::EdgeId fallthrough{first_edge.value + 1};
    std::optional<StmtId> alternate;
    if (node.arms->fallthrough || HasCopies(fallthrough))
      alternate = drafts_[Arm(draft, origin, node.arms->fallthrough, fallthrough)].statement;
    const auto statement = Statement(IfStmt{*expression, drafts_[taken].statement, alternate}, origin);
    Append(draft, statement); tree_.operations.push_back({op, statement});
  }
  void EmitSwitch(std::uint32_t index, std::size_t parent) {
    const auto& proof = *control_.switches;
    const auto& region = proof.regions[index];
    Require(!exceptions_ && !switch_statements_[index], Error::kControl);
    const auto& first = *proof.clauses[*switch_tests_[region.entry.value]].test;
    const TreeOriginId origin{graph_.ops[first.branch.value].origin.value};
    // The prelude stays in its original scope. Wrap only the actual
    // dispatch and its ordered tails, never duplicate a shared body.
    auto enclosing = parent;
    for (auto i = region.tails.size(); i-- > 0;) {
      const ScopeId level{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes,{ScopeKind::kBlock,drafts_[enclosing].scope});
      const auto inner = Block(level,origin,drafts_[enclosing].activation);
      const auto wrapper = drafts_[inner].statement;
      switch_statements_[proof.WrapperSlot(index,i)] = wrapper;
      if (enclosing != parent) Append(enclosing,wrapper);
      enclosing = inner;
      PushSyntax(tasks_,{SwitchBodyEntry(control_,region.tails[i]),inner});
    }
    const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
    PushSyntax(tree_.scopes, {ScopeKind::kBlock, drafts_[enclosing].scope});
    const auto body = Block(scope, origin);
    const auto statement =
        Statement(SwitchStmt{drafts_[body].statement, {}}, origin);
    switch_statements_[index] = statement;
    // Only the first test has an unconditional prelude. Later test programs
    // must already be wholly owned by their case expression (or pure anchors).
    std::optional<analysis::EdgeId> default_exit;
    auto at = region.entry;
    while (true) {
      Require(proof.blocks[at.value] &&
                  proof.blocks[at.value]->region == index &&
                  proof.blocks[at.value]->Dispatch(),
              Error::kControl);
      const auto& source = graph_.blocks[at.value];
      if (at != region.entry)
        for (std::uint32_t o = 0; o < source.op_count; ++o) {
          const auto id = source.first_op.value + o;
          const auto& op = graph_.ops[id];
          Require(
              op.life != analysis::ValueLife::kLive ||
                  evaluation_.operations[id].kind != EvaluationKind::kRoot ||
                  analysis::IsValueOperation<analysis::ValueBranch>(op.operation) ||
                  analysis::IsValueOperation<analysis::ValueJump>(op.operation),
              Error::kOwnership);
        }
      EmitBlock(control_.nodes[at.value], parent, true);
      const auto test = switch_tests_[at.value];
      const auto edge =
          test ? proof.clauses[*test].test->miss : source.first_edge;
      Require(source.edge_count != 0, Error::kControl);
      const auto next = graph_.edges[edge.value].target;
      // A miss that bypasses earlier tails owns its edge program in
      // the explicit default. A natural miss keeps it on the predicate.
      if (test && (region.follow == next || (region.miss_break &&
                   proof.ports[region.miss_break->port].edge == edge)) &&
          HasCopies(edge)) default_exit = edge;
      if (!test) RequireNoCopies(edge);
      if (!proof.blocks[next.value] ||
          proof.blocks[next.value]->region != index ||
          !proof.blocks[next.value]->Dispatch())
        break;
      at = next;
    }
    if (enclosing != parent)
      Append(parent,*switch_statements_[proof.WrapperSlot(index,region.tails.size()-1)]);
    Append(enclosing, statement);
    const auto clause_block = [&](TreeOriginId here) {
      const ScopeId child_scope{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kBlock, scope});
      return Block(child_scope, here);
    };
    bool predicate_cases = false;
    for (std::uint32_t c = region.first_clause;
         c < region.first_clause + region.clause_count; ++c) {
      const auto& clause = proof.clauses[c];
      const auto here =
          clause.test
              ? TreeOriginId{graph_.ops[clause.test->branch.value].origin.value}
              : origin;
      const ScopeId child_scope{
          static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kBlock, scope});
      const auto child = Block(child_scope, here);
      std::optional<ExprId> condition, matched, missed;
      if (clause.test) {
        const auto& test = *clause.test;
        // Factoring the right operand into a switch header would move it
        // before the first key. Keep the complete comparison at its site.
        predicate_cases |= !test.discriminant_on_left;
        condition = forest_.operations[test.branch.value];
        Require(condition.has_value(), Error::kOwnership);
        // A case expression runs during dispatch only. Its match program
        // must not run when an earlier case falls into the same body.
        if ((!clause.entry_break || proof.ports[clause.entry_break->port].kind == SwitchPortKind::kGroupBreak) &&
            HasCopies(test.match))
          matched = DecisionEdge(test.match, true, here);
        if (default_exit != test.miss && HasCopies(test.miss))
          missed = DecisionEdge(test.miss, false, here);
        predicate_cases |= matched.has_value() || missed.has_value();
      }
      Append(
          body,
          Statement(SwitchCaseStmt{condition, drafts_[child].statement, matched, missed,
                                   !clause.test || clause.test->discriminant_on_left}, here));
      if (const auto entry = SwitchClauseEntry(control_, clause, graph_.blocks.size()))
        PushSyntax(tasks_, {*entry, child});
    }
    if (default_exit || region.miss_break) {
      const auto child = clause_block(origin);
      if (region.miss_break)
        PushSyntax(tasks_,{ControlId{static_cast<std::uint32_t>(graph_.blocks.size()+region.miss_break->port)},child});
      else EmitEdge(*default_exit, child);
      Append(body, Statement(SwitchCaseStmt{{}, drafts_[child].statement}, origin));
    }
    std::get<SwitchStmt>(tree_.statements[statement.value].statement)
        .predicate_cases = predicate_cases;
  }
  void EmitExceptionUnit(ControlId id, std::size_t draft) {
    const auto& unit = exceptions_->control.units[id.value];
    if (const auto* region = std::get_if<TryControlUnit>(&unit)) {
      EmitTry(region->region, draft);
      return;
    }
    // A port emits no operation/copy. Its optional next node is the common
    // loop transfer; the original phase edge already placed any phi copies.
    if (std::holds_alternative<TryExitUnit>(unit)) return;
    if(const auto* close=std::get_if<ProtocolCloseUnit>(&unit)) {
      Require(iteration_ && iteration_->closes[id.value],Error::kControl);
      const auto& stages = iteration_->close_stages;
      if (!stages.transfers.empty() && stages.transfers[id.value]) {
        const auto& range = stages.entries[id.value];
        EmitAssignments(forest_.close_assignments, range.first, range.count, draft);
      }
      if(close->pending.kind==analysis::PendingCompletionKind::kReturn || close->pending.kind==analysis::PendingCompletionKind::kThrow) {
        Require(id.value<forest_.for_of_exits.size() && forest_.for_of_exits[id.value],Error::kBinding);
        const auto value=*forest_.for_of_exits[id.value];const auto origin=tree_.expressions[value.value].origin;
        Append(draft,Statement(close->pending.kind==analysis::PendingCompletionKind::kReturn?TreeStatement{ReturnStmt{value}}:TreeStatement{ThrowStmt{value}},origin));
      }
      if (iteration_->closes[id.value]->transfer == id) {
        Require(close->pending.kind == analysis::PendingCompletionKind::kBreak, Error::kControl);
        const TreeOriginId origin{static_cast<std::uint32_t>(tree_.origins.size())};
        Require(tree_.origins.size() < tree_.origins.capacity(), Error::kResourceLimit);
        tree_.origins.emplace_back(EdgeOrigin{iteration_->closes[id.value]->edge});
        Append(draft, Statement(BreakStmt{IterationBreakTarget(close->protocol.value, id)}, origin));
      }
      return;
    }
    const auto block = std::get<PhaseControlUnit>(unit).block;
    const auto& phase = graph_.phases[block.value];
    const auto& node = control_.nodes[id.value];
    if (phase.phase == analysis::ExceptionPhase::kCatch && catch_ranges_[block.value]) {
      const auto& range = forest_.catches[*catch_ranges_[block.value]];
      EmitAssignments(forest_.catch_assignments, range.first, range.count, draft);
    }
    if (phase.phase == analysis::ExceptionPhase::kCommit && phase.operation &&
        analysis::IsValueOperation<analysis::ValueBranch>(graph_.ops[phase.operation->value].operation)) {
      if (const auto* route = YieldReturnBranch(evaluation_, *phase.operation)) {
        EmitEdge(route->next, draft); return;
      }
      if (enumeration_) if (const auto member = evaluation_.for_in->operations[phase.operation->value];
          member && member->role == ForInRole::kDecision) {
        const auto& protocol = evaluation_.for_in->loops[member->loop];
        const auto& placement = enumeration_->loops[member->loop];
        if (placement.loop) EmitEdge(protocol.body_edge, draft);
        else EmitNativeEnumeration(member->loop, draft, placement.body);
        return;
      }
      if(iteration_)if(const auto m=evaluation_.for_of->operations[phase.operation->value];m && m->role==ForOfRole::kDecision){EmitEdge(iteration_->loops[m->protocol.value].success,draft);return;}
      EmitBranch(*phase.operation, node, graph_.blocks[block.value].first_edge, draft);
      return;
    }
    EmitBlock(node, draft);
  }
  void EmitTry(analysis::TryId region, std::size_t parent) {
    const auto& planned = *exceptions_->control.regions[region.value];
    const auto& source = exceptions_->regions.regions[region.value];
    Require(source.binding && catch_symbols_[source.binding->block.value], Error::kBinding);
    const auto parameter = *catch_symbols_[source.binding->block.value];
    const TreeOriginId origin{static_cast<std::uint32_t>(tree_.origins.size())};
    Require(tree_.origins.size() < tree_.origins.capacity(), Error::kResourceLimit);
    tree_.origins.emplace_back(TryOrigin{region});
    const ScopeId body_scope{static_cast<std::uint32_t>(tree_.scopes.size())};
    PushSyntax(tree_.scopes, {ScopeKind::kBlock, drafts_[parent].scope});
    const ScopeId handler_scope{static_cast<std::uint32_t>(tree_.scopes.size())};
    PushSyntax(tree_.scopes, {ScopeKind::kCatch, drafts_[parent].scope});
    const auto body = Block(body_scope, origin), handler = Block(handler_scope, origin);
    Require(tree_.symbols[parameter.value].scope == kBodyScope, Error::kBinding);
    tree_.symbols[parameter.value].scope = handler_scope;
    Append(parent, Statement(TryStmt{drafts_[body].statement,
        CatchClause{parameter, drafts_[handler].statement}, {}}, origin));
    PushSyntax(tasks_, {planned.handler, handler});
    PushSyntax(tasks_, {planned.body, body});
  }
  void EmitCells(analysis::OpId allocation, std::size_t draft, TreeOriginId origin) {
    WitnessScope witness(*this, TreeObligation::kDeferredDeclaration, At(allocation));
    Require(bool(evaluation_.cells), Error::kBinding);
    if (!analysis::IsValueOperation<analysis::ValueEnvironmentPush>(graph_.ops[allocation.value].operation)) return;
    const auto& cells = evaluation_.cells->cells.cells;
    // Verified CellPlan storage is ordered by allocation then slot. A binary
    // search avoids rescanning every cell for each environment operation.
    auto cell = std::lower_bound(cells.begin(), cells.end(), allocation,
        [&](const Cell& item, analysis::OpId site) {
          const auto* local = std::get_if<AllocatedCell>(&item.storage);
          return local && local->allocation < site;
        });
    for (; cell != cells.end(); ++cell) {
      const auto* local = std::get_if<AllocatedCell>(&cell->storage);
      if (!local || local->allocation != allocation) break;
      const auto index = static_cast<std::size_t>(cell - cells.begin());
      if (carried_ && carried_->cells[index]) continue;
      const auto symbol = forest_.bindings.cells[index];
      tree_.symbols[symbol.value].scope = drafts_[draft].scope;
      // Retain the original allocation scope. A deferred first store may
      // narrow it only under the independent private-lifetime proof.
      const auto& deferred = evaluation_.cells->deferred;
      if (index < deferred.size() && deferred[index]) {
        if (deferred_drafts_.empty()) {
          deferred_drafts_.resize(deferred.size());
        }
        Require(!deferred_drafts_[index], Error::kBinding);
        deferred_drafts_[index] = draft;
        continue;
      }
      Append(draft, Statement(DeclarationStmt{symbol, {}}, origin));
    }
    if (carried_) for (const auto cell : carried_->SeedCells(allocation)) {
      const auto reset = EmitCarriedSeed(*carry_pending_[cell.value], origin,
          [&](TreeExpression expr, TreeOriginId where) {
            return AddExpression(std::move(expr), where);
          });
      Append(draft, Statement(ExpressionStmt{reset}, origin));
    }
  }
  void CarryBindings() {
    if (!carried_) return;
    Grow(carry_pending_, carried_->cells.size());
    carry_pending_.resize(carried_->cells.size());
    for (const auto& slot : carried_->cells) {
      if (!slot) continue;
      const auto symbol = SymbolId{static_cast<std::uint32_t>(tree_.symbols.size())};
      carry_pending_[slot->cell.value] = symbol;
      tree_.symbols.push_back({kBodyScope, SyntheticName(u"carry", symbol.value),
          BindingKind::kCompilerTemporary, DeclarationKind::kLet,
          NameEvidence::kSynthesized, TemporaryReason::kEnvironmentCarry});
    }
  }
  void EmitCarriedDeclarations(LoopId loop, std::size_t draft, TreeOriginId origin) {
    if (!carried_) return;
    for (const auto cell : carried_->LoopCells(loop)) {
      const auto current = forest_.bindings.cells[cell.value];
      tree_.symbols[current.value].scope = drafts_[draft].scope;
      const auto initialized = EmitCarriedDeclaration(current, *carry_pending_[cell.value],
          origin, [&](TreeExpression expr, TreeOriginId where) {
            return AddExpression(std::move(expr), where);
          });
      Append(draft, Statement(initialized, origin));
    }
  }
  void RewriteCarriedAccesses() {
    if (!carried_) return;
    std::size_t reads = 0, writes = 0;
    for (const auto& access : carried_->operations) {
      if (!access) continue;
      reads += access->kind == CarriedAccessKind::kLoad;
      writes += access->kind == CarriedAccessKind::kStore;
    }
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    Require(tree_.names.capacity() < kMaxId && tree_.properties.capacity() <= kMaxId - writes &&
        tree_.expressions.size() <= kMaxId - reads &&
        writes <= (kMaxId - reads - tree_.expressions.size()) / 2, Error::kResourceLimit);
    // The rewrite keeps each source node borrowed through its append.
    Require(GrowSyntax(tree_.expressions, reads + 2 * writes), Error::kResourceLimit);
    Grow(tree_.properties, tree_.properties.capacity() + writes);
    Grow(tree_.names, tree_.names.capacity() + 1);
    const NameId key{static_cast<std::uint32_t>(tree_.names.size())};
    tree_.names.emplace_back(u"0");
    const auto emit = [&](TreeExpression expr, TreeOriginId origin) {
      return AddExpression(std::move(expr), origin);
    };
    const auto property = [&](DataProperty prop) {
      const auto id = PropertyId{static_cast<std::uint32_t>(tree_.properties.size())};
      tree_.properties.push_back(std::move(prop));
      return id;
    };
    for (std::size_t i = 0; i < carried_->operations.size(); ++i) {
      const auto& access = carried_->operations[i];
      if (!access) continue;
      const auto cell = access->cell.value;
      const auto symbol = forest_.bindings.cells[cell];
      const auto storage = access->UsesPending() ? *carry_pending_[cell] : symbol;
      WitnessScope witness(*this, TreeObligation::kBindings,
          At(analysis::OpId{static_cast<std::uint32_t>(i)}));
      if (access->kind == CarriedAccessKind::kGuard) {
        // Retain the common completed-store guard elision only for its exact
        // proved original input. Dynamic guards need their explicit syntax.
        Require(evaluation_.operations[i].kind == EvaluationKind::kCellGuard,
            Error::kBinding);
        continue;
      }
      const auto expression = forest_.operations[i];
      if (access->kind == CarriedAccessKind::kLoad &&
          evaluation_.operations[i].kind == EvaluationKind::kElidedPure) {
        Require(!expression, Error::kBinding);
        continue;
      }
      Require(expression.has_value(), Error::kBinding);
      auto& node = tree_.expressions[expression->value];
      const auto origin = TreeOriginId{graph_.ops[i].origin.value};
      Require(node.origin == origin, Error::kOrigin);
      switch (access->kind) {
        case CarriedAccessKind::kLoad:
        case CarriedAccessKind::kSnapshot: {
          const auto* read = std::get_if<SymbolExpr>(&node.expression);
          Require(read && read->symbol == symbol, Error::kBinding);
          if (access->kind == CarriedAccessKind::kLoad)
            node.expression = MemberExpr{emit(SymbolExpr{storage}, origin), key};
          break;
        }
        case CarriedAccessKind::kStore:
        case CarriedAccessKind::kRestore: {
          auto* assign = std::get_if<AssignmentExpr>(&node.expression);
          auto* target = assign ? std::get_if<SymbolTarget>(&assign->target) : nullptr;
          Require(target && target->symbol == symbol, Error::kBinding);
          target->symbol = storage;
          const bool consumed = i < evaluation_.assignment_consumers.size() &&
              evaluation_.assignment_consumers[i].has_value();
          if (access->kind == CarriedAccessKind::kRestore) {
            Require(!consumed, Error::kBinding);
          } else {
            // Keep the original RHS expression and writeback occurrence.
            assign->value = EmitCarriedSlotWrap(key, assign->value, origin, emit, property);
            if (consumed) {
              const auto write = emit(*assign, origin);
              node.expression = MemberExpr{write, key};
            }
          }
          break;
        }
        case CarriedAccessKind::kGuard: break;
      }
    }
  }
  std::optional<StmtId>& IterationStatement(std::uint32_t i) {
    const auto loop=iteration_->loops[i].loop;
    if(loop)return loops_[loop->value];
    Require(iteration_->single_pass && i<single_pass_statements_.size(),Error::kControl);
    return single_pass_statements_[i];
  }
  StmtId IterationBreakTarget(std::uint32_t i, ControlId transfer) {
    Require(IterationStatement(i).has_value(), Error::kControl);
    if (const auto route = iteration_->exit_copies.Transfer(transfer))
      return drafts_[break_drafts_[*route]].statement;
    if (const auto scope = exhaustion_drafts_[i]) return drafts_[*scope].statement;
    return *IterationStatement(i);
  }
  StmtId LoopBreakTarget(LoopId loop, StmtId fallback) const {
    if (enumeration_) if (const auto native = enumeration_->wrappers[loop.value])
      if (const auto scope = enumeration_exhaustion_drafts_[*native]) return drafts_[*scope].statement;
    return fallback;
  }
  void EmitIterationLoop(std::uint32_t i, std::size_t parent, ControlId body) {
    Require(iteration_drafts_[i] && iteration_parents_[i] && IterationStatement(i),
        Error::kControl);
    PlaceNativeLoop(*iteration_parents_[i], parent, drafts_[exhaustion_drafts_[i].value_or(*iteration_drafts_[i])].scope);
    const auto& exits = iteration_->exit_copies;
    const auto first = exits.First(i), end = exits.First(i + 1);
    auto target = parent;
    if (const auto scope = exhaustion_drafts_[i]) {
      target = *scope;
      Append(parent, drafts_[target].statement);
    }
    const auto outer = target;
    for (auto r = end; r > first;) {
      const auto inner = break_drafts_[--r];
      Append(target, drafts_[inner].statement);
      target = inner;
    }
    Append(target, *IterationStatement(i));
    EmitEdge(iteration_->loops[i].exhausted, target);
    for (const auto& step : exits.Exhaustion(i)) {
      if (const auto* edge = std::get_if<analysis::EdgeId>(&step)) {
        EmitEdge(*edge, target, true);
      } else {
        const auto op = std::get<analysis::OpId>(step);
        Require(!throw_ranges_[op.value] && !OwnedExpressionPrefix(op) &&
            !forest_.Initialization(op) && forest_.operations[op.value], Error::kOwnership);
        const auto expression = *forest_.operations[op.value];
        tree_.operations.push_back({op, expression});
        EmitRootStatement(op, expression, target);
      }
    }
    // A normal completion executes its own program and skips every other
    // continuation. A labelled break reaches its program after native close.
    const auto loop = *IterationStatement(i);
    for (auto r = first; r < end; ++r) {
      const auto origin = tree_.statements[loop.value].origin;
      if (r == first || !exits.routes[r - 1].resume)
        Append(target, Statement(BreakStmt{drafts_[outer].statement}, origin));
      target = r + 1 == end ? outer : break_drafts_[r + 1];
      EmitEdge(exits.routes[r].edge, target);
      if (const auto& resume = exits.routes[r].resume) {
        if (const auto* label = std::get_if<ForwardScopeId>(&*resume)) {
          Require(regions_[label->value].has_value(), Error::kControl);
          Append(target, Statement(BreakStmt{*regions_[label->value]}, origin));
          continue;
        }
        const auto& jump = std::get<ForOfLoopResume>(*resume);
        Require(loops_[jump.loop.value].has_value(), Error::kControl);
        const auto destination = *loops_[jump.loop.value];
        const auto statement = jump.kind == LoopTransferKind::kContinue ?
            TreeStatement{ContinueStmt{destination}} :
            TreeStatement{BreakStmt{LoopBreakTarget(jump.loop, destination)}};
        Append(target, Statement(statement, origin));
      }
    }
    PushSyntax(tasks_, {body, *iteration_drafts_[i]});
  }
  void EmitIteration(analysis::OpId op,std::size_t draft) {
    const auto member=*evaluation_.for_of->operations[op.value];
    const auto& view=iteration_->loops[member.protocol.value];
    if(member.role==ForOfRole::kAcquisition) {
      // Acquisition still enters its original exception port. The tree flow
      // verifier checks this prefix at acquisition even if a wrapper owns the
      // eventual loop statement.
      if (throw_ranges_[op.value]) {
        const auto& range = forest_.throws[*throw_ranges_[op.value]];
        EmitAssignments(forest_.throw_assignments, range.first, range.count, draft);
      }
      const auto* target=std::get_if<SymbolId>(&forest_.bindings.values[view.binding.value]);
      Require(target && forest_.operations[op.value] && !IterationStatement(member.protocol.value),Error::kBinding);
      const TreeOriginId origin{graph_.ops[op.value].origin.value};
      auto parent_scope = drafts_[draft].scope;
      // The native iterator's abrupt completion leaves this enclosing block,
      // bypassing the natural-exhaustion copies after the loop. The break
      // still leaves the native iterator and runs its close exactly once.
      const auto i = member.protocol.value;
      const auto first = iteration_->exit_copies.First(i), end = iteration_->exit_copies.First(i + 1);
      if (first != end || !iteration_->exit_copies.Exhaustion(i).empty() ||
          (!view.exhaustion_only && HasCopies(view.exhausted))) {
        const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
        PushSyntax(tree_.scopes, {ScopeKind::kBlock, parent_scope});
        exhaustion_drafts_[i] = Block(scope, origin);
        parent_scope = scope;
      }
      for (auto r = end; r > first;) {
        const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
        PushSyntax(tree_.scopes, {ScopeKind::kBlock, parent_scope});
        break_drafts_[--r] = Block(scope, origin);
        parent_scope = scope;
      }
      const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kBlock, parent_scope});
      const auto body=Block(scope,origin);
      const auto statement=Statement(ForOfStmt{*forest_.operations[op.value],*target,drafts_[body].statement,
          ForOfBinding::kAssignment,{},view.lowering,
          evaluation_.for_of->identity.loops[i].await ? analysis::IteratorMode::kAsync : analysis::IteratorMode::kSync},origin);
      iteration_drafts_[member.protocol.value]=body;iteration_parents_[member.protocol.value]=draft;IterationStatement(member.protocol.value)=statement;
    }
    // State shared with an enclosing protocol can be labeled with the inner one
    // before that loop exists. The final census records this dead transport.
    if(member.role==ForOfRole::kTransport && !IterationStatement(member.protocol.value))return;
    Require(IterationStatement(member.protocol.value) && !iteration_recorded_[op.value],Error::kControl);
    tree_.operations.push_back({op,*IterationStatement(member.protocol.value)});iteration_recorded_[op.value]=1;
  }
  void EmitEnumeration(analysis::OpId op, std::size_t draft) {
    const auto member = *evaluation_.for_in->operations[op.value];
    const auto& protocol = evaluation_.for_in->loops[member.loop];
    const auto& placement = enumeration_->loops[member.loop];
    const auto i = member.loop;
    if (op == protocol.acquisition) {
      if (throw_ranges_[op.value]) {
        const auto& range = forest_.throws[*throw_ranges_[op.value]];
        EmitAssignments(forest_.throw_assignments, range.first, range.count, draft);
      }
      const auto key = std::get_if<SymbolId>(&forest_.bindings.values[protocol.key.value]);
      Require(key && forest_.operations[op.value] && !enumeration_statements_[i], Error::kBinding);
      const TreeOriginId origin{graph_.ops[op.value].origin.value};
      auto parent = drafts_[draft].scope;
      if (placement.NeedsExhaustionScope(HasCopies(protocol.done_edge))) {
        const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
        PushSyntax(tree_.scopes, {ScopeKind::kBlock, parent});
        enumeration_exhaustion_drafts_[member.loop] = Block(scope, origin);
        parent = scope;
      }
      const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kBlock, parent});
      const auto body = Block(scope, origin);
      const auto statement = Statement(ForInStmt{*forest_.operations[op.value], *key, drafts_[body].statement}, origin);
      enumeration_statements_[i] = statement;
      enumeration_parents_[i] = draft;
      enumeration_drafts_[i] = body;
      if (placement.loop) loops_[placement.loop->value] = statement;
      else {
        const ScopeId child_scope{static_cast<std::uint32_t>(tree_.scopes.size())};
        PushSyntax(tree_.scopes, {ScopeKind::kBlock, scope});
        const auto child = Block(child_scope, origin);
        enumeration_drafts_[i] = child;
        Append(body, drafts_[child].statement);
        const auto finish = enumeration_exhaustion_drafts_[i];
        const auto target = finish ? drafts_[*finish].statement : statement;
        Append(body, Statement(BreakStmt{target}, {graph_.ops[protocol.decision.value].origin.value}));
      }
      // Only private, nonthrowing protocol transport lies before first next
      // (ForInPlan). Emit its phi initialization before the native event; the
      // acquisition's original origin/scope and exception route stay explicit.
    }
    Require(enumeration_statements_[i].has_value(), Error::kControl);
    tree_.operations.push_back({op, *enumeration_statements_[i]});
  }
  void EmitNativeEnumeration(std::uint32_t i, std::size_t parent, std::optional<ControlId> body) {
    Require(enumeration_drafts_[i] && enumeration_parents_[i] && enumeration_statements_[i], Error::kControl);
    const auto& placement = enumeration_->loops[i];
    const auto& protocol = evaluation_.for_in->loops[i];
    const auto statement = *enumeration_statements_[i];
    const auto syntax = std::get<ForInStmt>(tree_.statements[statement.value].statement);
    const auto scope = enumeration_exhaustion_drafts_[i];
    const auto outer = scope ? drafts_[*scope].scope :
        std::get<BlockStmt>(tree_.statements[syntax.body.value].statement).scope;
    PlaceNativeLoop(*enumeration_parents_[i], parent, outer);
    if (scope) Append(parent, drafts_[*scope].statement);
    const auto target = scope.value_or(parent);
    Append(target, statement);
    EmitEdge(protocol.done_edge, target);
    if (placement.exhaustion) PushSyntax(tasks_, {*placement.exhaustion, target});
    if (!placement.loop) EmitEdge(protocol.body_edge, *enumeration_drafts_[i]);
    if (body) PushSyntax(tasks_, {*body, *enumeration_drafts_[i]});
  }
  void PlaceNativeLoop(std::size_t acquisition, std::size_t wrapper, ScopeId scope) {
    // Protocol analysis proves the acquisition-to-first-step order and the
    // copy/exception consumers retain the raw sites. Unconditional blocks
    // of the same projected path share the activation, not the lexical scope.
    Require(drafts_[acquisition].activation == drafts_[wrapper].activation, Error::kControl);
    tree_.scopes[scope.value].parent = drafts_[wrapper].scope;
  }
  void EmitRegion(ControlId id, const ControlNode& node,std::size_t draft) {
    Require(control_.forward_regions != nullptr,Error::kControl);
    if(const auto* wrapper=std::get_if<RegionControl>(&node.synthetic); !exceptions_ && wrapper &&
        control_.forward_regions->regions[wrapper->scope.value].prefix && !forward_prefixes_[node.block.value]) {
      const auto count=ForwardPrefixLength(graph_,node.block);forward_prefixes_[node.block.value]=count;
      EmitBlock(control_.nodes[node.block.value],draft,false,0,count);
    }
    Require(tree_.origins.size()<tree_.origins.capacity(),Error::kResourceLimit);
    const TreeOriginId origin{static_cast<std::uint32_t>(tree_.origins.size())};
    if(const auto* wrapper=std::get_if<RegionControl>(&node.synthetic)) {
      const auto& region=control_.forward_regions->regions[wrapper->scope.value];
      tree_.origins.emplace_back(RegionOrigin{{node.block.value},
          region.target ? std::optional{ControlId{region.target->value}} : std::nullopt});
      const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kBlock,drafts_[draft].scope});
      const auto body=Block(scope,origin,drafts_[draft].activation);
      Require(!regions_[wrapper->scope.value],Error::kControl);
      regions_[wrapper->scope.value]=drafts_[body].statement;
      Append(draft,drafts_[body].statement);PushSyntax(tasks_, {region.body,body});return;
    }
    const auto& transfer=std::get<RegionTransfer>(node.synthetic);
    Require(regions_[transfer.scope.value].has_value(),Error::kControl);
    // EmitBlock/Arm already emitted the exact source edge's assignments. This
    // statement only leaves the lexical region; it must not repeat those copies.
    const auto source = RegionTransferOrigin(control_, id, transfer, exceptions_, iteration_ ? &*iteration_ : nullptr);
    Require(source.has_value(), Error::kOrigin);
    tree_.origins.push_back(*source);
    const auto route = iteration_ ? iteration_->exit_copies.Transfer(id) : std::nullopt;
    const auto target = route ? drafts_[break_drafts_[*route]].statement : *regions_[transfer.scope.value];
    Append(draft,Statement(BreakStmt{target},origin));
  }
  void EmitLoop(ControlId id, const ControlNode& region, std::size_t draft) {
    const TreeOriginId origin{static_cast<std::uint32_t>(tree_.origins.size())};
    Require(tree_.origins.size() < tree_.origins.capacity(), Error::kResourceLimit);
    if(const auto* scope=std::get_if<IteratorScopeControl>(&region.synthetic)) {
      const auto i=scope->protocol.value;
      Require(iteration_ && iteration_->single_pass && i<iteration_->loops.size(),Error::kControl);
      EmitIterationLoop(i,draft,iteration_->loops[i].header);
      return;
    }
    if (const auto* wrapper = std::get_if<LoopControl>(&region.synthetic)) {
      const auto& loop = control_.loops[wrapper->loop.value];
      if(iteration_ && iteration_->wrappers[wrapper->loop.value]) {
        Require(!carried_ || carried_->LoopCells(wrapper->loop).empty(), Error::kBinding);
        const auto i=*iteration_->wrappers[wrapper->loop.value];
        EmitIterationLoop(i,draft,loop.body);
        return;
      }
      if (enumeration_ && enumeration_->wrappers[wrapper->loop.value]) {
        Require(!carried_ || carried_->LoopCells(wrapper->loop).empty(), Error::kBinding);
        EmitNativeEnumeration(*enumeration_->wrappers[wrapper->loop.value], draft, loop.body);
        return;
      }
      const auto header = exceptions_ ? ExceptionNodeBlock(*exceptions_, {loop.header.value}) :
          std::optional<analysis::WorkBlockId>{loop.header};
      Require(header.has_value(), Error::kOrigin);
      tree_.origins.emplace_back(LoopOrigin{*header});
      const ScopeId scope{static_cast<std::uint32_t>(tree_.scopes.size())};
      PushSyntax(tree_.scopes, {ScopeKind::kBlock, drafts_[draft].scope});
      const auto body = Block(scope, origin);
      const auto statement = Statement(LoopStmt{drafts_[body].statement}, origin);
      EmitCarriedDeclarations(wrapper->loop, body, origin);
      Require(!loops_[wrapper->loop.value], Error::kControl);
      loops_[wrapper->loop.value] = statement;
      Append(draft, statement);
      PushSyntax(tasks_, {loop.body, body});
      return;
    }
    const auto& transfer = std::get<LoopTransfer>(region.synthetic);
    Require(loops_[transfer.loop.value].has_value(), Error::kControl);
    if (const auto* edge = std::get_if<analysis::EdgeId>(&transfer.source)) {
      auto source = exceptions_ ? ExceptionArcOrigin(*exceptions_, {edge->value}) :
          std::optional<TreeOrigin>{EdgeOrigin{*edge}};
      if(!source && iteration_ && edge->value<control_.edges.size()) {
        const auto owner=control_.edges[edge->value].owner;
        if(owner.value<iteration_->closes.size() && iteration_->closes[owner.value])source=EdgeOrigin{iteration_->closes[owner.value]->edge};
      }
      Require(source.has_value(), Error::kOrigin);
      tree_.origins.push_back(*source);
    } else {
      const auto projected = control_.loops[std::get<LoopId>(transfer.source).value].header;
      const auto header = exceptions_ ? ExceptionNodeBlock(*exceptions_, {projected.value}) :
          std::optional<analysis::WorkBlockId>{projected};
      Require(header.has_value(), Error::kOrigin);
      tree_.origins.emplace_back(LoopOrigin{*header});
    }
    const auto target = *loops_[transfer.loop.value];
    if (iteration_) if (const auto route = iteration_->exit_copies.Transfer(id)) {
      Append(draft, Statement(BreakStmt{drafts_[break_drafts_[*route]].statement}, origin));
      return;
    }
    switch (transfer.kind) {
      case LoopTransferKind::kBreak: {
        auto exit = target;
        if (iteration_) if (const auto native = iteration_->wrappers[transfer.loop.value])
          exit = IterationBreakTarget(*native,id);
        Append(draft, Statement(BreakStmt{LoopBreakTarget(transfer.loop, exit)}, origin));
        break;
      }
      case LoopTransferKind::kContinue: Append(draft, Statement(ContinueStmt{target}, origin)); break;
    }
  }
  void Flatten() {
    Grow(tree_.children, links_.size());
    for (const auto& draft : drafts_) {
      auto& block = std::get<BlockStmt>(tree_.statements[draft.statement.value].statement);
      block.first_child = static_cast<std::uint32_t>(tree_.children.size());
      block.child_count = draft.count;
      auto child = draft.first;
      while (child) {
        PushSyntax(tree_.children, links_[*child].statement);
        child = links_[*child].next;
      }
    }
  }
  void CheckIterationRecovery() {
    if (iteration_check_ == InitialIterationCheck::kAfterDescendantClasses) return;
    auto verified = CheckInitialIterationRecovery(graph_, evaluation_, tree_, *flow_->original);
    if (const auto* failure = std::get_if<FunctionTreeFailure>(&verified)) throw *failure;
    // Initial recovery checks its own peak and retains no projection graph.
  }

  void CheckSemantics(const CompletionPlan* completions = nullptr) {
    WitnessScope witness(*this, TreeObligation::kSemantics, {});
    CompactTreeStorage();
    // Verification borrows the completed syntax. Only the flow contributes
    // to the remaining legacy accounting after assembly.
    auto assembly = AssemblyFacts(true, completions);
    TreeSemanticFailure semantic_failure;
    auto checked = exceptions_
        ? VerifyExceptionTreeSemantics(graph_, *exceptions_, evaluation_, tree_, constants_, TreeControlCheck::kReuseInBuild, &semantic_failure, &assembly, admitted_environments_)
        : VerifyTreeSemantics(graph_, control_, evaluation_, tree_, constants_, &semantic_failure, TreeControlCheck::kReuseInBuild, &assembly, admitted_environments_);
    iteration_.reset();
    enumeration_.reset();
    auto* semantics = std::get_if<TreeSemantics>(&checked);
    if (!semantics) {
      const auto error = std::get<TreeSemanticError>(checked);
      if (error == TreeSemanticError::kWorkLimit) throw Error::kWorkLimit;
      if (error == TreeSemanticError::kResourceLimit) throw Error::kResourceLimit;
      witness_.location = semantic_failure.location;
      witness_.census = semantic_failure.census;
      Fail(Error::kSemantics, semantic_failure, TreeObligation::kSemantics);
    }
    CheckCaptures(semantics->flow);
    // Verification's peak was checked while its scratch was live. The
    // protocol projection and caller now coexist only with the retained flow.
    flow_ = std::move(semantics->flow);
  }

  void CaptureNames() {
    WitnessScope witness(*this, TreeObligation::kCapture, {});
    if (!incoming_) return;
    const auto& cells = incoming_->cells;
    Require(syntax_.captures.empty() && syntax_.identity == cells.identity &&
        syntax_.method == cells.child && graph_.revision == cells.child_revision &&
        graph_.cfg_revision == cells.child_cfg, Error::kCapture);
    Require(syntax_.names.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    auto bound = BindCaptureAliases(cells, incoming_->parent, syntax_.owner,
        {static_cast<std::uint32_t>(syntax_.names.size())},
        incoming_->class_anchor ? &*incoming_->class_anchor : nullptr);
    const auto* error = std::get_if<CaptureTreeError>(&bound);
    if (error) {
      if (*error == CaptureTreeError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == CaptureTreeError::kWorkLimit) throw Error::kWorkLimit;
      Fail(Error::kCapture, std::monostate{}, TreeObligation::kCapture);
    }
    auto aliases = std::get<CaptureAliases>(std::move(bound));

    Grow(syntax_.names, syntax_.names.size() + aliases.names.size());
    for (auto& name : aliases.names) { syntax_.names.push_back(std::move(name)); }
    syntax_.captures = std::move(aliases.aliases);
    constants_.name_count = syntax_.names.size();
  }

  void CheckCaptures(TreeFlow& flow) {
    if (!incoming_) return;
    if (incoming_->class_inner && !tree_.class_scope) {
      try {
        incoming_->class_inner->Project(tree_,graph_,
                                       evaluation_.cells ? &evaluation_.cells->cells : nullptr,
                                       flow,incoming_->class_name);
        if (tree_.class_inner) {
          tree_.class_scope=incoming_->class_inner;
          VerifyClassInnerScope(tree_);
          TreeSemanticFailure detail;
          // Class capture projection changes the tree. Build() has already
          // checked the original control for this graph.
          auto assembly = AssemblyFacts();
          auto checked = exceptions_
              ? VerifyExceptionTreeSemantics(graph_, *exceptions_, evaluation_, tree_, constants_, TreeControlCheck::kReuseInBuild, &detail, &assembly, admitted_environments_)
              : VerifyTreeSemantics(graph_, control_, evaluation_, tree_, constants_, &detail, TreeControlCheck::kReuseInBuild, &assembly, admitted_environments_);
          if (const auto* error=std::get_if<TreeSemanticError>(&checked)) {
            if (*error==TreeSemanticError::kResourceLimit) throw Error::kResourceLimit;
            if (*error==TreeSemanticError::kWorkLimit) throw Error::kWorkLimit;
            if (detail.location.operation) witness_.location = detail.location;
            Fail(Error::kSemantics,detail,TreeObligation::kSemantics);
          }
          auto verified=std::get<TreeSemantics>(std::move(checked));
          flow=std::move(verified.flow);
        }

      } catch (TreeStructureError error) {
        if (error==TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
        if (error==TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
        Fail(Error::kCapture,error,TreeObligation::kCapture);
      }
    }
    // Consume the same correspondence just checked for operands and origins.
    // Neither the tree nor evaluation input changes between these consumers.
    const auto verified = VerifyCaptureTree(incoming_->cells, incoming_->parent, {tree_, flow},
        incoming_->class_anchor ? &*incoming_->class_anchor : nullptr);
    if (const auto* error = std::get_if<CaptureTreeError>(&verified)) {
      if (*error == CaptureTreeError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == CaptureTreeError::kWorkLimit) throw Error::kWorkLimit;
      Fail(Error::kCapture, std::monostate{}, TreeObligation::kCapture);
    }
  }

  const analysis::ValueProgram& graph_;
  const ControlPlan& control_;
  struct SelectionPath { std::optional<ControlId> control; analysis::WorkBlockId terminal; bool include_terminal = true; };
  PhaseArena assembly_;
  std::pmr::vector<TreeAnchor> anchors_{&assembly_};
  std::pmr::vector<SelectionPath> selection_paths_{&assembly_};
  std::vector<SelectionRegion> logicals_;
  std::pmr::vector<BranchPolarity> branch_polarity_{&assembly_};
  struct DecisionPart { analysis::OpId branch; ExprId condition; };
  std::pmr::vector<DecisionPart> decision_path_{&assembly_};
  std::pmr::vector<ExprId> decision_roots_{&assembly_};
  std::vector<std::uint8_t> decision_declarations_;
  std::pmr::vector<std::optional<std::size_t>> logical_branches_{&assembly_};
  std::pmr::vector<std::uint8_t> original_prefixes_{&assembly_};
  const EvaluationPlan& evaluation_;
  FunctionSyntax syntax_;
  std::size_t initial_names_, initial_texts_, initial_captures_;
  ExpressionConstants constants_;

  ExpressionForest forest_;
  FunctionTree tree_;
  std::optional<TreeFlow> flow_;
  TreeBuildPurpose purpose_;
  std::optional<ForOfEmissionView> iteration_;
  std::pmr::vector<std::optional<std::size_t>> iteration_drafts_{&assembly_}, iteration_parents_{&assembly_}, exhaustion_drafts_{&assembly_};
  std::pmr::vector<std::size_t> break_drafts_{&assembly_};
  std::pmr::vector<std::optional<StmtId>> single_pass_statements_{&assembly_};
  std::pmr::vector<std::uint8_t> iteration_recorded_{&assembly_};
  std::optional<ForInEmissionView> enumeration_;
  std::pmr::vector<std::optional<std::size_t>> enumeration_drafts_{&assembly_}, enumeration_parents_{&assembly_}, enumeration_exhaustion_drafts_{&assembly_};
  std::pmr::vector<std::optional<StmtId>> enumeration_statements_{&assembly_};
  std::pmr::vector<std::optional<std::uint32_t>> switch_entries_{&assembly_}, switch_tests_{&assembly_};
  std::pmr::vector<std::optional<StmtId>> switch_statements_{&assembly_};
  std::pmr::vector<GateResume> gate_resumes_{&assembly_};
  std::pmr::vector<BlockDraft> drafts_{&assembly_};
  // Per deferred cell: the draft of its allocation's own block statement.
  std::pmr::vector<std::optional<std::size_t>> deferred_drafts_{&assembly_};
  std::optional<CarriedLifetimes> carried_;
  std::pmr::vector<std::optional<SymbolId>> carry_pending_{&assembly_};
  std::pmr::vector<ChildLink> links_{&assembly_};
  std::pmr::vector<RegionTask> tasks_{&assembly_};
  std::pmr::vector<NameId> name_order_{&assembly_};
  std::pmr::vector<NameId> reserved_names_{&assembly_};
  std::size_t next_binding_name_ = 0;
  std::pmr::vector<std::optional<std::size_t>> edge_ranges_{&assembly_};
  std::pmr::vector<std::optional<StmtId>> loops_{&assembly_}, regions_{&assembly_};
  std::pmr::vector<std::optional<std::uint32_t>> forward_prefixes_{&assembly_};
  std::optional<std::size_t> entry_range_;
  const IncomingCaptureTree* incoming_;
  const ExceptionTreeInput* exceptions_;
  std::optional<ExceptionTreeInput> checked_exceptions_;
  std::pmr::vector<std::optional<SymbolId>> catch_symbols_{&assembly_};
  std::pmr::vector<std::uint8_t> embedded_stage_entries_{&assembly_};
  std::size_t field_snapshots_ = 0;
  std::size_t field_prefixes_ = 0;
  bool has_inline_close_operand_ = false;
  bool has_inline_literal_stages_ = false;
  bool has_close_field_tails_ = false;
  std::pmr::vector<std::optional<std::size_t>> catch_ranges_{&assembly_}, throw_ranges_{&assembly_};
  RecoveryMode recovery_;
  const ClassInitializerTreeInput* class_input_ = nullptr;
  bool class_outer_ = false;
  const analysis::ValueEnvironments* admitted_environments_;
  InitialIterationCheck iteration_check_;
};

std::variant<TreeStorage, FunctionTreeFailure> CheckInitialIterationRecovery(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, const FunctionTree& tree,
    const OriginalFlow& original) {
  const bool for_of = original.iterations.has_value();
  if (!for_of && original.enumerations.empty()) return TreeStorage{};
  auto checked = for_of ? VerifyInitialForOfRecovery(tree, original)
                        : VerifyInitialForInRecovery(tree, original);
  if (const auto* storage = std::get_if<TreeStorage>(&checked)) return *storage;
  const auto error = std::get<TreeStructureError>(checked);
  if (error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
  if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
  const auto acquisition = for_of ? evaluation.for_of->identity.loops.front().acquisition
                                  : evaluation.for_in->loops.front().acquisition;
  FunctionTreeFailure failure{Error::kSemantics};
  failure.method = tree.method;
  failure.cause = error;
  failure.tree = TreeFailureEvidence{
      for_of ? TreeObligation::kForOfRecovery : TreeObligation::kForInRecovery,
      OperationLocation(graph, acquisition, tree.method)};
  return failure;
}

std::variant<ConstructedFunction, FunctionTreeFailure> BuildFunctionTree(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, FunctionSyntax syntax,
    ExpressionConstants constants,
    const IncomingCaptureTree* incoming, RecoveryMode recovery) {
  return BuildFunctionTree(graph, control, evaluation, std::move(syntax), constants, incoming, recovery, nullptr);
}
std::variant<ConstructedFunction, FunctionTreeFailure> BuildFunctionTree(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, FunctionSyntax syntax,
    ExpressionConstants constants,
    const IncomingCaptureTree* incoming, RecoveryMode recovery,
    const analysis::ValueEnvironments* admitted_environments) {
  const MethodPerformanceScope performance(MethodPhase::kTree);
  try {
    auto draft = TreeBuilder(graph, control, evaluation, std::move(syntax), constants, incoming,
                       nullptr, recovery, TreeBuildPurpose::kFunction, nullptr, admitted_environments).Build();
    return ConstructedFunction{std::move(draft.tree), std::move(draft.flow)};
  } catch (Error error) { return error;
  } catch (const FunctionTreeFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<ClassInitializerTreeDraft, FunctionTreeFailure>
BuildClassInitializerTreeDraft(const analysis::ValueProgram& graph,
                               const ControlPlan& control,
                               const EvaluationPlan& evaluation,
                               FunctionSyntax syntax,
                               ExpressionConstants constants,
                               const ClassInitializerTreeInput& input) {
  try {

    auto verified = VerifyClassSelfScope(input.original, input.initialization,
                                         input.scope);
    if (const auto* failure =
            std::get_if<ClassSelfInitializationFailure>(&verified)) {
      if (failure->kind == ClassSelfInitializationError::kResourceLimit)
        return Error::kResourceLimit;
      if (failure->kind == ClassSelfInitializationError::kWorkLimit)
        return Error::kWorkLimit;
      return Error::kCapture;
    }
    if (input.family >= input.original.families.size()) return Error::kCapture;
    const auto& family = input.original.families[input.family].family;
    if (input.member >= family.members.size() || family.members[input.member].function.Dynamic() ||
        &family.members[input.member].function.Graph() != &graph ||
        syntax.owner != family.Owner(FamilyId{input.member}) ||
        syntax.method != family.members[input.member].function.Method())
      return Error::kCapture;
    const auto* phase = family.members[input.member].function.Phase();
    std::optional<ExceptionTreeInput> exceptions;
    if (phase) {
      auto original = phase->TreeInput();
      if (&original.control.skeleton != &control) return Error::kControl;
      exceptions.emplace(WithResultStages(original, evaluation));
    }
    auto built =
        TreeBuilder(graph, control, evaluation, std::move(syntax), constants, nullptr, exceptions ? &*exceptions : nullptr, RecoveryMode::kCompleteOnly,
                    TreeBuildPurpose::kClassInitializerDraft, &input)
            .Build();
    if (!built.class_bindings) return Error::kBinding;
    return ClassInitializerTreeDraft{
        std::move(built.tree), std::move(*built.class_bindings),
        std::move(built.class_expressions)};
  } catch (Error e) {
    return e;
  } catch (const FunctionTreeFailure& f) {
    return f;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
std::variant<ExceptionFunctionDraft, FunctionTreeFailure> BuildExceptionFunctionDraft(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, FunctionSyntax syntax,
    ExpressionConstants constants,
    const IncomingCaptureTree* incoming, FunctionSyntax* failed_syntax) {
  return BuildExceptionFunctionDraft(graph, exceptions, evaluation, std::move(syntax), constants, incoming, failed_syntax, nullptr);
}
std::variant<ExceptionFunctionDraft, FunctionTreeFailure> BuildExceptionFunctionDraft(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, FunctionSyntax syntax,
    ExpressionConstants constants,
    const IncomingCaptureTree* incoming, FunctionSyntax* failed_syntax,
    const analysis::ValueEnvironments* admitted_environments, InitialIterationCheck iteration_check) {
  const MethodPerformanceScope performance(MethodPhase::kTree);
  const auto staged = WithResultStages(exceptions, evaluation);
  TreeBuilder builder(graph, staged.control.skeleton, evaluation,
      std::move(syntax), constants, incoming, &staged, RecoveryMode::kCompleteOnly,
      TreeBuildPurpose::kFunction, nullptr, admitted_environments, iteration_check);
  try {
    return builder.Build();
  } catch (Error error) { return error;
  } catch (const FunctionTreeFailure& failure) {
    if (failed_syntax && (failure.cell_scope_escape || failure.RetrySelectionStatements() ||
        failure.RetrySavedReceiver() ||
        (failure.tree && (failure.tree->obligation == TreeObligation::kControlVerification ||
                          failure.tree->obligation == TreeObligation::kFlow)) ||
        (failure.tree && failure.tree->census && failure.tree->census->kind == TreeCensusError::kOrphanExpression)))
      *failed_syntax = builder.ReleaseFailedSyntax();
    return failure;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<ForInTreeDraft, FunctionTreeFailure> BuildForInTreeDraft(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, FunctionSyntax syntax, ExpressionConstants constants) {
  if (!evaluation.for_in) return Error::kControl;
  try {
    auto built = TreeBuilder(graph, exceptions.control.skeleton, evaluation,
        std::move(syntax), constants, nullptr, &exceptions).Build();
    return ForInTreeDraft{std::move(built.tree), std::move(*built.flow)};
  } catch (Error error) { return error;
  } catch (const FunctionTreeFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<ForOfTreeDraft,FunctionTreeFailure> BuildForOfTreeDraft(
    const analysis::ValueProgram& graph,const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation,FunctionSyntax syntax,ExpressionConstants constants) {
  if(!evaluation.for_of)return Error::kControl;
  try {
    auto built=TreeBuilder(graph,exceptions.control.skeleton,evaluation,std::move(syntax),constants,nullptr,&exceptions,RecoveryMode::kCompleteOnly,TreeBuildPurpose::kForOfDraft).Build();
    return ForOfTreeDraft{std::move(built.tree), std::move(*built.flow)};
  } catch(Error e){return e;}catch(const FunctionTreeFailure& f){return f;}
  catch(const std::bad_alloc&){return Error::kResourceLimit;}catch(const std::length_error&){return Error::kResourceLimit;}
}
}  // namespace abcd::source
