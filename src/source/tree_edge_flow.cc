// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "assignment_values.h"
#include "tree_edge_flow.h"
#include "for_in_emission.h"
#include "for_of_evaluation.h"
#include "completion_tree.h"
#include "expression_children.h"

namespace abcd::source {
namespace {
void Require(bool condition, TreeFlowError error) { if (!condition) throw error; }
}  // namespace

TreeEdgeFlow::TreeEdgeFlow(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const FunctionTree& tree, TreeFlow& flow,
    std::span<std::uint8_t> declared, std::span<std::uint8_t> assigned,
    TreeCheckBudget& budget, const CompletionTreeView& sequences,
    const ForOfEmissionView* iteration, const ForInEmissionView* enumeration)
    : graph_(graph), evaluation_(evaluation), tree_(tree), sequences_(sequences), flow_(flow),
      declared_(declared), assigned_(assigned), budget_(budget), iteration_(iteration), enumeration_(enumeration) {
  if (enumeration_) {
    budget.Array(flow.forwarded_stage_assignments, enumeration_->stages.assignments.size());
    ScratchArray(embedded_forwarding_, enumeration_->stages.before.size());
    budget.Array(flow.enumeration_step_assignments, enumeration_->step_stages.assignment_count);
  }
  if (iteration_) budget.Array(flow.for_of->step_assignments, iteration_->step_stages.assignment_count);
  if (iteration_ && !iteration_->close_stages.before.empty()) {
    budget.Array(flow.close_assignments, iteration_->close_stages.assignments.size());
    ScratchArray(close_staged_, iteration_->close_stages.entries.size());
    ScratchArray(embedded_closes_, iteration_->close_stages.entries.size());
  }
  budget.Array(flow.shared_stages, evaluation.exception_emission.assignments.size());
  ScratchArray(shared_staged_, evaluation.exception_emission.groups.size());
  ScratchArray(embedded_staged_, evaluation.exception_emission.groups.size());
  if (!evaluation.phis) return;
  budget.Array(flow.phis, graph.values.size());
  ScratchArray(bundles_, graph.edges.size());
  budget.Array(flow.copies, evaluation.phis->bundles.size());
  ScratchArray(visited_, evaluation.phis->bundles.size());
  if (evaluation.exceptions) {
    ScratchArray(throws_, graph.ops.size());
    ScratchArray(catches_, graph.blocks.size());
    budget.Array(flow.catch_slots, evaluation.exceptions->slots.size());
    budget.Array(flow.catch_commits, evaluation.exceptions->commits.size());
    ScratchArray(committed_, evaluation.exceptions->commits.size());
    for (std::size_t i = 0; i < evaluation.exceptions->commits.size(); ++i) {
      budget.Step();
      const auto& commit = evaluation.exceptions->commits[i];
      Require(!catches_[commit.block.value], TreeFlowError::kControl);
      catches_[commit.block.value] = i;
      if (!iteration_ || !iteration_->exit_copies.Private(commit.first))
        budget.Array(flow.catch_commits[i], commit.count);
    }
  }
  for (std::size_t i = 0; i < evaluation.phis->bundles.size(); ++i) {
    budget.Step();
    const auto& bundle = evaluation.phis->bundles[i];
    const auto* edge = std::get_if<analysis::EdgeId>(&bundle.incoming);
    if (edge) {
      Require(edge->value < bundles_.size() && !bundles_[edge->value], TreeFlowError::kControl);
      bundles_[edge->value] = i;
    } else {
      Require(!entry_, TreeFlowError::kControl);
      entry_ = i;
    }
    auto& copies = flow.copies[i];
    copies.incoming = bundle.incoming;
    if (edge && enumeration_ && enumeration_->Suppresses(*edge)) {
      visited_[i] = 1;
      continue;
    }
    if (edge && iteration_ && iteration_->exit_copies.Suppresses(*edge)) {
      if (iteration_->exit_copies.Placement(*edge) == ForOfCopyPlacement::kStepSnapshot)
        visited_[i] = 1; // The repeated native event is covered by normal-edge saves.
      continue;
    }
    if (evaluation.exceptions) {
      if (const auto* stage = std::get_if<ThrowCopies>(&evaluation.exceptions->placements[i])) {
        bool ordinary=false;
        for(std::size_t p=bundle.first;p<std::size_t(bundle.first)+bundle.count;++p) {
          budget.Step();ordinary|=!ProtocolConsumedCopy(*evaluation.exceptions,*evaluation.phis,p) && !ResultCopy(p);
        }
        if(ordinary || (!evaluation.exception_emission.bundles.empty() && evaluation.exception_emission.bundles[i])) {
          if (!evaluation.exception_emission.bundles.empty() && evaluation.exception_emission.bundles[i]) {
            copies.stage_group = evaluation.exception_emission.bundles[i];
            visited_[i] = 1;  // Relation coverage, not a second physical statement.
          } else {
            Require(!throws_[stage->operation.value], TreeFlowError::kControl);
            throws_[stage->operation.value] = i;
            budget.Array(copies.expressions, PrefixCount(i));
          }
        } else visited_[i]=1;  // Every copy is consumed: nothing to stage at this throw.
        continue;
      }
    }
    budget.Array(copies.expressions, bundle.schedule.steps.size());
    budget.Array(copies.temporaries, bundle.schedule.temporaries);
  }
}

bool TreeEdgeFlow::ResultCopy(std::size_t copy) const {
  return flow_.result_stages && flow_.result_stages->copies[copy].has_value();
}
bool TreeEdgeFlow::ResultSlot(CatchSlotId slot) const {
  return flow_.result_stages && flow_.result_stages->saved_slots[slot.value];
}
std::size_t TreeEdgeFlow::PrefixCount(std::size_t bundle) const {
  if (!flow_.result_stages) return StagedCopyCount(*evaluation_.exceptions, *evaluation_.phis, bundle);
  const auto& b = evaluation_.phis->bundles[bundle]; std::size_t count = 0;
  for (std::size_t i = b.first; i < std::size_t(b.first) + b.count; ++i) {
    budget_.Step(); count += !ProtocolConsumedCopy(*evaluation_.exceptions, *evaluation_.phis, i) && !ResultCopy(i);
  }
  return count;
}
std::size_t TreeEdgeFlow::SharedCount(const StageGroup& group) const {
  if (iteration_ && iteration_->exit_copies.ReplacesStage(
      std::get<ThrowCopies>(evaluation_.exceptions->placements[group.bundle]).edge)) return 0;
  if (!flow_.result_stages) return group.count;
  std::size_t count = 0;
  for (std::size_t i = group.first; i < std::size_t(group.first) + group.count; ++i) {
    budget_.Step(); count += !ResultSlot(evaluation_.exception_emission.assignments[i].slot);
  }
  return count;
}
void TreeEdgeFlow::IndexResults() {
  if (!flow_.result_stages) return;
  const auto& index = *flow_.result_stages;
  budget_.Array(flow_.result_assignments, index.writes.size());
  budget_.Array(flow_.staged_values, tree_.expressions.size());
  const auto update_at = [&](std::size_t i) -> std::optional<analysis::OpId> {
    budget_.Step();
    const auto update = *index.writes[i].producer;
    if (evaluation_.operations[update.value].kind != EvaluationKind::kPostfixUpdate ||
        index.producers[update.value].first != i) return {};
    return update;
  };
  std::size_t postfix_count = 0;
  for (std::size_t i = index.invocation.count; i < index.writes.size(); ++i)
    postfix_count += update_at(i).has_value();
  budget_.Array(flow_.postfix_values, postfix_count);
  std::size_t postfix = 0;
  if (postfix_count) for (std::size_t i = index.invocation.count; i < index.writes.size(); ++i) {
    const auto update = update_at(i);
    if (!update) continue;
    const auto source = PostfixSource(graph_, evaluation_, *update);
    Require(source && PostfixUpdateOf(graph_, evaluation_, *source) == update &&
        flow_.expressions[source->value] && !flow_.expressions[update->value], TreeFlowError::kPlacement);
    const auto expression = *flow_.expressions[source->value];
    const auto origin = TreeOriginId{graph_.ops[source->value].origin.value};
    const auto& node = tree_.expressions[expression.value];
    const auto* sequence = std::get_if<SequenceExpr>(&node.expression);
    Require(sequence && node.origin == origin, TreeFlowError::kSnapshot);
    const auto& before = tree_.expressions[sequence->left.value];
    const auto* save = std::get_if<AssignmentExpr>(&before.expression);
    const auto* target = save ? std::get_if<SymbolTarget>(&save->target) : nullptr;
    const auto& after = tree_.expressions[sequence->right.value];
    const auto* tail = std::get_if<SequenceExpr>(&after.expression);
    Require(target && tail && before.origin == origin && after.origin == origin, TreeFlowError::kSnapshot);
    const auto& returned = tree_.expressions[tail->right.value];
    const auto* read = std::get_if<SymbolExpr>(&returned.expression);
    Require(read && read->symbol == target->symbol && returned.origin == origin, TreeFlowError::kSnapshot);
    flow_.postfix_values[postfix++] = {*source, *update, expression, sequence->left, tail->right, target->symbol};
    flow_.expressions[source->value] = save->value;
    flow_.expressions[update->value] = tail->left;
  }
  for (std::size_t p = 0; p < index.producers.size(); ++p) {
    budget_.Step(); const auto range = index.producers[p]; if (!range.count) continue;
    Require(flow_.expressions[p].has_value(), TreeFlowError::kPlacement);
    auto value = *flow_.expressions[p];
    // Recover the actual enclosure from operation placement, not the builder's
    // output vector. Reverse walk follows outer-to-inner assignment evaluation.
    for (std::size_t j = range.count; j; --j) {
      budget_.Step(); const auto i = range.first + j - 1;
      Require(value.value < tree_.expressions.size(), TreeFlowError::kPlacement);
      const auto& node = tree_.expressions[value.value];
      const auto* assignment = std::get_if<AssignmentExpr>(&node.expression);
      Require(assignment && std::holds_alternative<SymbolTarget>(assignment->target) &&
          node.origin.value == graph_.ops[p].origin.value && !flow_.staged_values[value.value], TreeFlowError::kSnapshot);
      flow_.result_assignments[i] = value;
      flow_.staged_values[value.value] = assignment->value; // Claimed below exactly once.
      value = assignment->value;
    }
    Require(value.value < tree_.expressions.size(), TreeFlowError::kPlacement);
    flow_.expressions[p] = value;
    for (std::size_t j = 0; j < range.count; ++j) {
      budget_.Step(); flow_.staged_values[flow_.result_assignments[range.first + j].value] = value;
    }
  }
  for (const auto& site : flow_.postfix_values) {
    budget_.Step();
    const auto old = *flow_.expressions[site.source.value];
    const auto next = *flow_.expressions[site.update.value];
    const auto& node = tree_.expressions[next.value];
    const auto* read = std::get_if<SymbolExpr>(&node.expression);
    const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[old.value].expression);
    const auto* action = sequence ? std::get_if<UpdateExpr>(&tree_.expressions[sequence->right.value].expression) : nullptr;
    Require(action && read && read->symbol == action->symbol &&
        node.origin.value == graph_.ops[site.update.value].origin.value &&
        !flow_.staged_values[site.expression.value], TreeFlowError::kSnapshot);
    flow_.staged_values[site.expression.value] = old;
  }
}
void TreeEdgeFlow::BindResults() {
  if (!flow_.result_stages) return;
  for (std::size_t i = 0; i < flow_.result_assignments.size(); ++i) {
    budget_.Step(); const auto& write = flow_.result_stages->writes[i];
    if (!write.producer) continue;
    const auto expression = flow_.result_assignments[i];
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    const auto symbol = std::get<SymbolTarget>(assignment.target).symbol;
    Bind(flow_.catch_slots[write.slot.value], symbol, TemporaryReason::kExceptionSnapshot);
    Require(!flow_.definitions.Find(expression), TreeFlowError::kSnapshot);
    flow_.definitions.Store(expression, {
        OriginalResultDefinition{*write.producer, write.value, assignment.value},
        symbol, *flow_.expressions[write.producer->value]}, budget_);
  }
}

void TreeEdgeFlow::ConsumeInvocationSaves(const BlockStmt& body, std::uint32_t& child) {
  if (!flow_.result_stages) return;
  const auto range = flow_.result_stages->invocation;
  const analysis::IncomingKey entry = analysis::MethodEntryKey{};
  for (std::size_t i = range.first; i < range.first + range.count; ++i) {
    budget_.Step(); const auto& write = flow_.result_stages->writes[i];
    Require(!write.producer, TreeFlowError::kSnapshot);
    const auto expression = Assignment(entry, body, child);
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    const auto symbol = std::get<SymbolTarget>(assignment.target).symbol;
    Bind(flow_.catch_slots[write.slot.value], symbol, TemporaryReason::kExceptionSnapshot);
    Require(!flow_.definitions.Find(expression), TreeFlowError::kSnapshot);
    flow_.definitions.Store(expression, {OriginalSavedDefinition{write.value, entry}, symbol, assignment.value}, budget_);
    flow_.result_assignments[i] = expression;
  }
}

void TreeEdgeFlow::Bind(std::optional<SymbolId>& binding, SymbolId symbol,
    TemporaryReason reason) {
  Require(symbol.value < tree_.symbols.size(), TreeFlowError::kSnapshot);
  const auto& declared = tree_.symbols[symbol.value];
  Require(declared.kind == BindingKind::kCompilerTemporary &&
      declared.scope == tree_.body_scope && declared.declaration == DeclarationKind::kLet &&
      declared.temporary == reason && declared_[symbol.value], TreeFlowError::kSnapshot);
  if (binding) {
    Require(*binding == symbol, TreeFlowError::kSnapshot);
  } else {
    // Different phi values, cycle saves, and ordinary snapshots cannot share
    // one provisional location. Coalescing requires a later interference proof.
    Require(!assigned_[symbol.value], TreeFlowError::kSnapshot);
    binding = symbol;
    assigned_[symbol.value] = 1;
  }
}

void TreeEdgeFlow::Consume(analysis::IncomingKey incoming, const BlockStmt& block,
    std::uint32_t& child, bool on_exhaustion) {
  const auto* edge = std::get_if<analysis::EdgeId>(&incoming);
  Require(!edge || edge->value < graph_.edges.size(), TreeFlowError::kControl);
  const bool placed = edge && iteration_ &&
      iteration_->exit_copies.Placement(*edge) == ForOfCopyPlacement::kOnExhaustion;
  if (placed && !on_exhaustion) return;
  Require(!on_exhaustion || placed, TreeFlowError::kSequence);
  ConsumeImpl(incoming, block, child, nullptr);
}
void TreeEdgeFlow::Decision(analysis::EdgeId incoming, ExprId expression, bool result) {
  std::optional<ExprId> sequence{expression}; std::uint32_t empty = 0;
  ConsumeImpl(incoming, BlockStmt{}, empty, &sequence);
  const auto* literal = std::get_if<TreeLiteral>(&tree_.expressions[sequence->value].expression);
  const auto* boolean = literal ? std::get_if<BooleanLiteral>(literal) : nullptr;
  Require(boolean && boolean->value == result, TreeFlowError::kControl);
}
void TreeEdgeFlow::SelectCopies(analysis::EdgeId incoming, analysis::ValueId phi, ExprId expression) {
  Require(SelectionCopyBinding(evaluation_, phi), TreeFlowError::kSnapshot);
  std::optional<ExprId> sequence{expression};
  std::uint32_t empty = 0;
  ConsumeImpl(incoming, BlockStmt{}, empty, &sequence);
  const auto* value = std::get_if<SymbolExpr>(&tree_.expressions[sequence->value].expression);
  Require(value && flow_.phis[phi.value] == value->symbol, TreeFlowError::kSnapshot);
}
void TreeEdgeFlow::ConsumeImpl(analysis::IncomingKey incoming, const BlockStmt& block,
    std::uint32_t& child, std::optional<ExprId>* sequence) {
  budget_.Step();
  if (!evaluation_.phis) return;
  std::optional<std::size_t> bundle;
  const auto* edge = std::get_if<analysis::EdgeId>(&incoming);
  if (edge) {
    Require(edge->value < bundles_.size(), TreeFlowError::kControl);
    bundle = bundles_[edge->value];
  } else bundle = entry_;
  if (!bundle) return;
  Require(!evaluation_.exceptions ||
      !std::holds_alternative<ThrowCopies>(evaluation_.exceptions->placements[*bundle]),
      TreeFlowError::kSequence);
  Require(!visited_[*bundle], TreeFlowError::kSequence);
  visited_[*bundle] = 1;
  const auto& schedule = evaluation_.phis->bundles[*bundle].schedule;
  auto& copies = flow_.copies[*bundle];
  for (std::size_t i = 0; i < schedule.steps.size(); ++i) {
    budget_.Step();
    ExprId expression{};
    if (sequence) {
      const auto* comma = std::get_if<SequenceExpr>(&tree_.expressions[(*sequence)->value].expression);
      Require(comma, TreeFlowError::kSequence);
      expression = comma->left; *sequence = comma->right;
      CheckAssignment(incoming, expression, true);
    } else expression = Assignment(incoming, block, child, true);
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    const auto& target = std::get<SymbolTarget>(assignment.target);
    const auto& destination = schedule.steps[i].destination;
    if (const auto* value = std::get_if<analysis::ValueId>(&destination)) {
      Require(value->value < flow_.phis.size(), TreeFlowError::kSnapshot);
      Bind(flow_.phis[value->value], target.symbol, TemporaryReason::kPhiJoin);
      flow_.definitions.Store(expression, {
          OriginalPhiDefinition{*value,incoming},target.symbol,assignment.value}, budget_);
    } else {
      const auto temporary = std::get<CopyTempId>(destination);
      Require(temporary.value < copies.temporaries.size(), TreeFlowError::kSnapshot);
      Bind(copies.temporaries[temporary.value], target.symbol, TemporaryReason::kParallelCopyCycle);
      if(const auto* operand=std::get_if<analysis::ValueOperand>(&schedule.steps[i].source))
        flow_.definitions.Store(expression, {
            OriginalSavedDefinition{*operand,incoming},target.symbol,assignment.value}, budget_);
    }
    if (tree_.expressions[assignment.value.value].origin != tree_.expressions[expression.value].origin) {
      const auto* operand = std::get_if<analysis::ValueOperand>(&schedule.steps[i].source);
      // The schedule retains its original operand identity. Its source
      // expression may be owned by the already checked canonical producer.
      const auto* value = operand ? std::get_if<analysis::ValueId>(operand) : nullptr;
      const auto* producer = value ? std::get_if<analysis::OpResult>(
          &graph_.values[ResolveEvaluationValue(evaluation_, *value).value].origin) : nullptr;
      const auto input = evaluation_.phis->bundles[*bundle].expression_input;
      const auto store = input ? AssignmentProducer(evaluation_, *input) : std::nullopt;
      const auto origin = store ? store : producer ? std::optional{producer->op} : std::nullopt;
      Require(origin && evaluation_.operations[origin->value].kind == EvaluationKind::kPhiInput &&
          flow_.expressions[origin->value] == assignment.value, TreeFlowError::kPlacement);
    }
    copies.expressions[i] = expression;
  }
  const auto* steps = StepPlan(edge);
  const auto step = steps ? steps->At(*edge) : LoopStepEdge{};
  for (std::uint32_t j = 0; j < step.count; ++j) {
    budget_.Step();
    ExprId expression;
    if (sequence) {
      const auto* comma = std::get_if<SequenceExpr>(&tree_.expressions[(*sequence)->value].expression);
      Require(comma, TreeFlowError::kSequence);
      expression = comma->left; *sequence = comma->right;
      CheckAssignment(incoming, expression, false);
    } else expression = Assignment(incoming, block, child);
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    const auto destination = std::get<SymbolTarget>(assignment.target).symbol;
    const auto& slot = steps->slots[step.first_slot + j];
    const auto* source = std::get_if<SymbolExpr>(&tree_.expressions[assignment.value.value].expression);
    Require(source && slot.repeat_value, TreeFlowError::kSnapshot);
    Bind(flow_.phis[slot.repeat_value->value], source->symbol, TemporaryReason::kPhiJoin);
    Bind(flow_.catch_slots[slot.slot.value], destination, TemporaryReason::kExceptionSnapshot);
    auto& assignments = enumeration_ && steps == &enumeration_->step_stages ?
        flow_.enumeration_step_assignments : flow_.for_of->step_assignments;
    auto& output = assignments[step.first_assignment + j];
    Require(!output, TreeFlowError::kSequence);
    output = expression;
    flow_.definitions.Store(expression, {
        OriginalSavedDefinition{*slot.repeat_value, incoming}, destination, assignment.value}, budget_);
  }
}

const LoopStepStages* TreeEdgeFlow::StepPlan(const analysis::EdgeId* edge) const {
  if (!edge) return nullptr;
  const auto* iteration = iteration_ && iteration_->step_stages.At(*edge).count ? &iteration_->step_stages : nullptr;
  const auto* enumeration = enumeration_ && enumeration_->step_stages.At(*edge).count ? &enumeration_->step_stages : nullptr;
  Require(!iteration || !enumeration, TreeFlowError::kSequence);
  return iteration ? iteration : enumeration;
}

void TreeEdgeFlow::Select(analysis::EdgeId incoming, analysis::ValueId expected, std::optional<SymbolId> target, ExprId value) {
  budget_.Step();
  Require(incoming.value < bundles_.size() && bundles_[incoming.value], TreeFlowError::kControl);
  Require(!StepPlan(&incoming), TreeFlowError::kSequence);
  const auto id = *bundles_[incoming.value];
  const auto& bundle = evaluation_.phis->bundles[id];
  Require(!visited_[id] && bundle.expression_input &&
      bundle.schedule.steps.size() == 1 && bundle.schedule.temporaries == 0, TreeFlowError::kSequence);
  if (evaluation_.exceptions) {
    const auto* normal = std::get_if<NormalCopies>(&evaluation_.exceptions->placements[id]);
    Require(normal && normal->edge == incoming, TreeFlowError::kSequence);
  }
  const auto* phi = std::get_if<analysis::ValueId>(&bundle.schedule.steps[0].destination);
  Require(phi && *phi == expected, TreeFlowError::kSnapshot);
  const bool fused = !evaluation_.logical_values.empty() && evaluation_.logical_values[phi->value].has_value();
  Require(target.has_value() != fused, TreeFlowError::kSnapshot);
  if (target) Bind(flow_.phis[phi->value], *target, TemporaryReason::kPhiJoin);
  visited_[id] = 1;
  auto& copies = flow_.copies[id]; copies.expressions.clear(); copies.selected = value;
}

bool TreeEdgeFlow::HasCopies(analysis::EdgeId edge) const {
  if (iteration_ && iteration_->step_stages.At(edge).count) return true;
  if (bundles_.empty() || !bundles_[edge.value]) return false;
  return !flow_.copies[*bundles_[edge.value]].expressions.empty();
}

ExprId TreeEdgeFlow::Assignment(analysis::IncomingKey incoming, const BlockStmt& block,
    std::uint32_t& child, bool allow_phi_expression) {
  Require(child < block.child_count, TreeFlowError::kSequence);
  const auto& statement = tree_.statements[sequences_.Child(block.first_child + child++).value];
  const auto* expression = std::get_if<ExpressionStmt>(&statement.statement);
  Require(expression != nullptr, TreeFlowError::kSequence);
  CheckAssignment(incoming, expression->expression, allow_phi_expression);
  Require(statement.origin == tree_.expressions[expression->expression.value].origin, TreeFlowError::kPlacement);
  return expression->expression;
}
void TreeEdgeFlow::CheckAssignment(analysis::IncomingKey incoming, ExprId expression, bool allow_phi_expression) {
  const auto& node = tree_.expressions[expression.value];
  const auto& origin = tree_.origins[node.origin.value];
  if (const auto* edge = std::get_if<analysis::EdgeId>(&incoming)) {
    const auto* source = std::get_if<EdgeOrigin>(&origin);
    Require(source && source->edge == *edge, TreeFlowError::kPlacement);
  } else Require(std::holds_alternative<EntryOrigin>(origin), TreeFlowError::kPlacement);
  const auto* assignment = std::get_if<AssignmentExpr>(&node.expression);
  Require(assignment && std::holds_alternative<SymbolTarget>(assignment->target) &&
      (allow_phi_expression || tree_.expressions[assignment->value.value].origin == node.origin),
      TreeFlowError::kPlacement);
}

void TreeEdgeFlow::Stage(analysis::OpId operation, const BlockStmt& block,
    std::uint32_t& child, ExprId* sequence) {
  budget_.Step();
  const auto& emission = evaluation_.exception_emission;
  const auto next = [&](analysis::IncomingKey incoming) {
    if (!sequence) return Assignment(incoming, block, child);
    const auto* comma = std::get_if<SequenceExpr>(&tree_.expressions[sequence->value].expression);
    Require(comma, TreeFlowError::kSequence);
    const auto expression = comma->left; *sequence = comma->right;
    CheckAssignment(incoming, expression, false); return expression;
  };
  if (!embedded_forwarding_.empty() && !embedded_forwarding_[operation.value]) {
    const auto& plan = enumeration_->stages;
    if (const auto& site = plan.before[operation.value]) {
      for (auto i = site->first; i < site->first + site->count; ++i) {
        budget_.Step(); const auto& row = plan.assignments[i];
        auto& saved = flow_.forwarded_stage_assignments[i];
        Require(!saved, TreeFlowError::kSequence);
        const auto expression = next(site->entry);
        const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
        const auto symbol = std::get<SymbolTarget>(assignment.target).symbol;
        Bind(flow_.catch_slots[row.slot.value], symbol, TemporaryReason::kExceptionSnapshot);
        saved = expression;
        flow_.definitions.Store(expression, {
            OriginalSavedDefinition{row.source, operation}, symbol, assignment.value}, budget_);
      }
    }
  }
  if (!emission.entries.empty())
  if (const auto g = emission.entries[operation.value]; g && !embedded_staged_[*g]) {
    Require(!shared_staged_[*g], TreeFlowError::kSequence); shared_staged_[*g] = 1;
    const auto& group = emission.groups[*g];
    const auto incoming = evaluation_.phis->bundles[group.bundle].incoming;
    for (std::uint32_t j = 0; j < group.count; ++j) {
      budget_.Step(); const auto a = group.first + j;
      const auto& expected = emission.assignments[a];
      if (ResultSlot(expected.slot)) continue;
      const auto expression = next(incoming);
      const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
      const auto symbol = std::get<SymbolTarget>(assignment.target).symbol;
      Bind(flow_.catch_slots[expected.slot.value], symbol, TemporaryReason::kExceptionSnapshot);
      flow_.shared_stages[a] = expression;
      flow_.definitions.Store(expression, {
          OriginalSavedDefinition{expected.source, group.entry}, symbol, assignment.value}, budget_);
    }
  }
  if (iteration_ && !iteration_->close_stages.before.empty())
    if (const auto* site = iteration_->SourceStage(operation))
      StageClose(site->unit, block, child, sequence, operation);
  if (throws_.empty() || !throws_[operation.value]) return;
  const auto index = *throws_[operation.value];
  if (flow_.copies[index].embedded_stage) return;
  Require(!visited_[index], TreeFlowError::kSequence);
  visited_[index] = 1;
  const auto& bundle = evaluation_.phis->bundles[index];
  std::size_t placed = 0;
  for (std::uint32_t i = 0; i < bundle.count; ++i) {
    budget_.Step();
    if(ProtocolConsumedCopy(*evaluation_.exceptions,*evaluation_.phis,bundle.first+i) || ResultCopy(bundle.first+i))continue;
    const auto slot = evaluation_.exceptions->staging[bundle.first + i];
    Require(slot.has_value(), TreeFlowError::kSnapshot);
    const auto expression = next(bundle.incoming);
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    Bind(flow_.catch_slots[slot->value], std::get<SymbolTarget>(assignment.target).symbol,
        TemporaryReason::kExceptionSnapshot);
    flow_.copies[index].expressions[placed++] = expression;
    // Record the same resolved operand used by the emitted expression and
    // shared stages. Operand correspondence still checks the raw phi copy.
    const auto source = ResolveEvaluationOperand(evaluation_, evaluation_.phis->copies[bundle.first + i].source);
    flow_.definitions.Store(expression, {
        OriginalSavedDefinition{source, operation},
        std::get<SymbolTarget>(assignment.target).symbol, assignment.value}, budget_);
  }
}

void TreeEdgeFlow::StageClose(ControlId unit, const BlockStmt& block, std::uint32_t& child,
    ExprId* sequence, std::optional<analysis::OpId> entry) {
  budget_.Step();
  const auto close = iteration_->StageEntry(unit);
  const auto& range = iteration_->close_stages.entries[unit.value];
  if (embedded_closes_[unit.value]) return;
  Require(!close_staged_[unit.value], TreeFlowError::kSequence);
  close_staged_[unit.value] = 1;
  const analysis::IncomingKey incoming{close.edge};
  for (auto i = range.first; i < range.first + range.count; ++i) {
    budget_.Step();
    ExprId expression;
    if (sequence) {
      const auto* comma = std::get_if<SequenceExpr>(&tree_.expressions[sequence->value].expression);
      Require(comma, TreeFlowError::kSequence);
      expression = comma->left; *sequence = comma->right;
      CheckAssignment(incoming, expression, false);
    } else expression = Assignment(incoming, block, child);
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    const auto symbol = std::get<SymbolTarget>(assignment.target).symbol;
    const auto& row = iteration_->close_stages.assignments[i];
    Bind(flow_.catch_slots[row.slot.value], symbol, TemporaryReason::kExceptionSnapshot);
    flow_.close_assignments[i] = expression;
    flow_.definitions.Store(expression, {
        entry ? OriginalSavedDefinition{row.source, *entry} : OriginalSavedDefinition{row.source, incoming},
        symbol, assignment.value}, budget_);
  }
}

void TreeEdgeFlow::EmbeddedStages(const std::function<void(analysis::OpId, ExprId)>& root_expression) {
  const auto& emission = evaluation_.exception_emission;
  if (embedded_forwarding_.empty() && close_staged_.empty() && emission.groups.empty() && std::none_of(throws_.begin(), throws_.end(), [&](const auto& local) {
        budget_.Step(); return local.has_value();
      })) return;
  std::pmr::vector<std::optional<ExprId>> parents{};
  std::pmr::vector<std::uint8_t> repeated{};
  ScratchArray(parents, tree_.expressions.size());
  ScratchArray(repeated, tree_.expressions.size());
  if (flow_.staged_values.empty()) budget_.Array(flow_.staged_values, tree_.expressions.size());
  for (std::uint32_t i = 0; i < tree_.expressions.size(); ++i) {
    budget_.Step(); VisitExpressionChildren(tree_, tree_.expressions[i].expression, [&](ExprId child) {
      budget_.Step(); Require(child.value < parents.size(), TreeFlowError::kPlacement);
      if (parents[child.value]) repeated[child.value] = 1;
      parents[child.value] = ExprId{i};
    });
  }
  bool staged_reference = false;
  std::pmr::vector<const PhaseSelectionOperand*> invocation_stages{};
  for (const auto& selection : evaluation_.phase_selections) {
    budget_.Step();
    if (!selection.StagedCall()) continue;
    if (invocation_stages.empty()) ScratchArray(invocation_stages, graph_.ops.size());
    const auto operation = selection.Consumer();
    Require(!invocation_stages[operation.value], TreeFlowError::kPlacement);
    invocation_stages[operation.value] = &selection;
  }
  const auto recover = [&](analysis::OpId operation, analysis::OpId entry,
                           analysis::EdgeId edge, std::size_t count,
                           bool* after_operands = nullptr) {
    budget_.Step(); const auto root = flow_.expressions[operation.value]; if (!root || !count) return false;
    auto outer = *root;
    const auto prefix = [&](ExprId id) -> const SequenceExpr* {
      const auto& syntax = tree_.expressions[id.value];
      const auto* sequence = std::get_if<SequenceExpr>(&syntax.expression);
      if (!sequence || syntax.origin.value != graph_.ops[operation.value].origin.value) return nullptr;
      const auto* origin = std::get_if<EdgeOrigin>(&tree_.origins[tree_.expressions[sequence->left.value].origin.value]);
      return origin && origin->edge == edge ? sequence : nullptr;
    };
    const auto* tail = invocation_stages.empty() ? nullptr : invocation_stages[operation.value];
    if (tail) {
      const auto& operation_syntax = tree_.expressions[outer.value].expression;
      const auto& op = graph_.ops[operation.value];
      Require(entry == operation && tail->input, TreeFlowError::kPlacement);
      std::optional<ExprId> operand;
      if (tail->StagedCall()->call == operation) {
        const auto* call = std::get_if<CallExpr>(&operation_syntax);
        Require(call && call->reference == CallReference::kMember && !call->array_arguments &&
            call->arguments.count == std::get<analysis::ValueInvoke>(op.operation).arguments, TreeFlowError::kPlacement);
        const auto first = op.first_use.value + op.use_count - call->arguments.count;
        Require(tail->input->value >= first && tail->input->value - first < call->arguments.count, TreeFlowError::kPlacement);
        operand = tree_.arguments[call->arguments.first + (tail->input->value - first)];
      } else {
        VisitExpressionChildren(tree_, operation_syntax, [&](ExprId child) {
          budget_.Step(); operand = child;
        });
      }
      Require(operand.has_value(), TreeFlowError::kPlacement);
      const auto argument = *operand;
      const auto& syntax = tree_.expressions[argument.value];
      const auto* sequence = std::get_if<SequenceExpr>(&syntax.expression);
      Require(sequence && !repeated[argument.value] && !flow_.staged_values[argument.value] &&
          syntax.origin.value == graph_.ops[operation.value].origin.value &&
          flow_.expressions[tail->branch.value] == sequence->left, TreeFlowError::kSequence);
      auto next = sequence->right;
      for (const auto root : tail->trailing) {
        budget_.Step();
        const auto& syntax = tree_.expressions[next.value];
        const auto* copy = std::get_if<SequenceExpr>(&syntax.expression);
        Require(copy && !repeated[next.value] &&
            syntax.origin.value == graph_.ops[operation.value].origin.value, TreeFlowError::kSequence);
        root_expression(root, copy->left);
        next = copy->right;
      }
      const auto first_stage = next;
      for (std::size_t i = 0; i < count; ++i) {
        budget_.Step();
        const auto* copy = prefix(next);
        Require(copy && !repeated[next.value], TreeFlowError::kSequence);
        next = copy->right;
      }
      const auto* symbol = std::get_if<SymbolExpr>(&tree_.expressions[next.value].expression);
      Require(symbol, TreeFlowError::kSnapshot);
      Bind(flow_.phis[tail->value.value], symbol->symbol, TemporaryReason::kPhiJoin);
      flow_.staged_values[argument.value] = sequence->left;
      std::uint32_t child = 0;
      auto value = first_stage;
      Stage(entry, BlockStmt{}, child, &value);
      Require(value == next && child == 0, TreeFlowError::kSequence);
      if (after_operands) *after_operands = true;
      return true;
    }
    const auto consume_prefix = [&](ExprId first) {
      auto body = first;
      for (std::size_t i = 0; i < count; ++i) {
        budget_.Step();
        const auto* sequence = prefix(body);
        Require(sequence && !repeated[body.value] && !flow_.staged_values[body.value], TreeFlowError::kSequence);
        body = sequence->right;
      }
      for (auto staged = first; staged != body;
           staged = std::get<SequenceExpr>(tree_.expressions[staged.value].expression).right) {
        budget_.Step();
        flow_.staged_values[staged.value] = body;
      }
      std::uint32_t child = 0;
      auto value = first;
      Stage(entry, BlockStmt{}, child, &value);
      Require(value == body && child == 0, TreeFlowError::kSequence);
      return body;
    };
    // A property placement initially points at the actual RHS, including
    // its leading saves. Check the original edges before publishing the
    // unstaged value for the independent operand and snapshot checks.
    if (const auto field = flow_.Initializer(operation)) {
      const auto& property = tree_.properties[field->value];
      if (entry != operation && property.computed_key && prefix(*property.computed_key)) {
        Require(property.kind == ObjectPropertyKind::kData &&
            property.name_setting == analysis::PropertyNameSetting::kNone, TreeFlowError::kPlacement);
        consume_prefix(*property.computed_key);
        return true;
      }
      // Match the leading save by its original edge before looking for an
      // RHS save followed by staging. A prefix can start with several copies
      // of this same edge, including when the field is its own entry.
      if (prefix(outer)) {
        flow_.expressions[operation.value] = consume_prefix(outer);
        return true;
      }
      const auto& syntax = tree_.expressions[outer.value];
      const auto* sequence = std::get_if<SequenceExpr>(&syntax.expression);
      if (entry == operation && after_operands && sequence && prefix(sequence->right) &&
          syntax.origin.value == graph_.ops[operation.value].origin.value) {
        const auto& save = tree_.expressions[sequence->left.value];
        const auto* assignment = std::get_if<AssignmentExpr>(&save.expression);
        const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
        Require(property.kind == ObjectPropertyKind::kData &&
            property.name_setting == analysis::PropertyNameSetting::kNone &&
            !repeated[outer.value] && !flow_.staged_values[outer.value] &&
            target && save.origin == syntax.origin && !repeated[sequence->left.value],
            TreeFlowError::kSequence);
        const auto result = consume_prefix(sequence->right);
        const auto& read = tree_.expressions[result.value];
        const auto* symbol = std::get_if<SymbolExpr>(&read.expression);
        Require(symbol && symbol->symbol == target->symbol && read.origin == syntax.origin &&
            !repeated[result.value], TreeFlowError::kSnapshot);
        std::optional<SymbolId> binding;
        Bind(binding, target->symbol, TemporaryReason::kFieldSnapshot);
        if (flow_.field_snapshot_uses.empty())
          budget_.Array(flow_.field_snapshot_uses, tree_.expressions.size());
        flow_.field_snapshot_uses[sequence->left.value] = flow_.field_snapshot_uses[result.value] = 1;
        flow_.staged_values[outer.value] = assignment->value;
        flow_.expressions[operation.value] = assignment->value;
        *after_operands = true;
        return true;
      }
    }
    const auto parent = parents[outer.value];
    if (!parent) return false;
    const auto* call = std::get_if<CallExpr>(&tree_.expressions[parent->value].expression);
    if (call && call->reference == CallReference::kMember && call->callee == root) {
      const auto* member = std::get_if<MemberExpr>(&tree_.expressions[root->value].expression);
      if (!member || member->lookup != analysis::PropertyLookup::kObject || !prefix(member->base)) return false;
      consume_prefix(member->base);
      staged_reference = true;
      return true;
    }
    const auto* first = prefix(*parent);
    if (!first || first->right != outer) return false;
    for (std::size_t i = 0; i < count; ++i) {
      budget_.Step(); Require(parents[outer.value] && !repeated[outer.value], TreeFlowError::kPlacement);
      const auto enclosing = *parents[outer.value];
      const auto* sequence = std::get_if<SequenceExpr>(&tree_.expressions[enclosing.value].expression);
      Require(sequence && sequence->right == outer &&
          tree_.expressions[enclosing.value].origin.value == graph_.ops[operation.value].origin.value,
          TreeFlowError::kPlacement);
      Require(!flow_.staged_values[enclosing.value], TreeFlowError::kPlacement);
      flow_.staged_values[enclosing.value] = *root; outer = enclosing;
    }
    std::uint32_t child = 0; auto value = outer;
    Stage(entry, BlockStmt{}, child, &value);
    Require(value == root && child == 0, TreeFlowError::kSequence);
    return true;
  };
  for (std::size_t g = 0; g < emission.groups.size(); ++g) {
    budget_.Step(); const auto& group = emission.groups[g];
    const auto count = SharedCount(group);
    if (!count) {
      // Original edges are covered by the verified group and result saves.
      // There is no syntax prefix to match, even on a lazy selection arm.
      shared_staged_[g] = embedded_staged_[g] = 1;
    } else {
      bool after_operands = false;
      const bool tail = group.position == StagePosition::kAfterOperands;
      const bool embedded = recover(group.root, group.entry,
          std::get<ThrowCopies>(evaluation_.exceptions->placements[group.bundle]).edge,
          count, tail ? &after_operands : nullptr);
      Require(!tail || (embedded && after_operands), TreeFlowError::kPlacement);
      if (embedded) embedded_staged_[g] = 1;
    }
  }
  for (std::size_t i = 0; i < throws_.size(); ++i) {
    budget_.Step(); if (!throws_[i]) continue;
    const auto bundle = *throws_[i]; const analysis::OpId operation{static_cast<std::uint32_t>(i)};
    auto& copies = flow_.copies[bundle];
    copies.embedded_stage = recover(operation, operation,
        std::get<ThrowCopies>(evaluation_.exceptions->placements[bundle]).edge,
        copies.expressions.size(), &copies.stage_after_operands);
  }
  for (std::uint32_t i = 0; i < embedded_forwarding_.size(); ++i) {
    budget_.Step(); const auto& site = enumeration_->stages.before[i];
    if (!site) continue;
    const analysis::OpId operation{i};
    if (recover(operation, operation, site->entry, site->count)) embedded_forwarding_[i] = 1;
  }
  if (iteration_) for (std::uint32_t i = 0; i < iteration_->close_stages.before.size(); ++i) {
    budget_.Step(); const auto* site = iteration_->SourceStage(analysis::OpId{i});
    if (!site) continue;
    bool after_operands = false;
    if (recover(site->execution, analysis::OpId{i}, iteration_->StageEntry(site->unit).edge,
        iteration_->close_stages.entries[site->unit.value].count, &after_operands)) embedded_closes_[site->unit.value] = 1;
  }
  if (staged_reference || !flow_.field_snapshot_uses.empty()) {
    // A staged member base or field RHS can contain another checked stage.
    // Each alias follows a syntax descendant. Compress the paths so operand
    // correspondence can recover the unstaged value with one lookup.
    auto& values = flow_.staged_values;
    for (auto& value : values) {
      budget_.Step();
      if (!value) continue;
      auto base = *value;
      while (values[base.value]) {
        budget_.Step();
        base = *values[base.value];
      }
      auto next = *value;
      value = base;
      while (next != base && values[next.value] != base) {
        budget_.Step();
        const auto id = next;
        next = *values[id.value];
        values[id.value] = base;
      }
    }
  }
}

void TreeEdgeFlow::Catch(analysis::WorkBlockId handler, const BlockStmt& block,
    std::uint32_t& child) {
  budget_.Step();
  if (catches_.empty() || !catches_[handler.value]) return;
  const auto index = *catches_[handler.value];
  Require(!committed_[index], TreeFlowError::kSequence);
  committed_[index] = 1;
  const auto& commit = evaluation_.exceptions->commits[index];
  const auto& source = graph_.blocks[handler.value];
  Require(source.edge_count == 1, TreeFlowError::kControl);
  for (std::uint32_t i = 0; i < commit.count; ++i) {
    budget_.Step();
    const auto slot = commit.first.value + i;
    const auto destination = evaluation_.exceptions->slots[slot].destination;
    const auto expression = Assignment(source.first_edge, block, child);
    const auto& assignment = std::get<AssignmentExpr>(tree_.expressions[expression.value].expression);
    Bind(flow_.phis[destination.value], std::get<SymbolTarget>(assignment.target).symbol,
        TemporaryReason::kPhiJoin);
    const auto* saved = std::get_if<SymbolExpr>(&tree_.expressions[assignment.value.value].expression);
    Require(saved != nullptr, TreeFlowError::kSnapshot);
    Bind(flow_.catch_slots[slot], saved->symbol, TemporaryReason::kExceptionSnapshot);
    flow_.catch_commits[index][i] = expression;
    flow_.definitions.Store(expression, {
        OriginalCatchDefinition{destination,handler},std::get<SymbolTarget>(assignment.target).symbol,assignment.value}, budget_);
  }
}

void TreeEdgeFlow::Forwarded(const ForInEmissionView& view) {
  if (!evaluation_.phis) return;
  for (std::size_t b = 0; b < evaluation_.phis->bundles.size(); ++b) {
    budget_.Step(); const auto* id = std::get_if<analysis::EdgeId>(&evaluation_.phis->bundles[b].incoming);
    if (!id) continue;
    const auto& edge = graph_.edges[id->value];
    if (!view.forwarded_blocks[edge.source.value] && !view.forwarded_blocks[edge.target.value]) continue;
    Require(flow_.copies[b].expressions.empty() && flow_.copies[b].temporaries.empty(), TreeFlowError::kSequence);
    visited_[b] = 1;
  }
  if (evaluation_.exceptions) for (std::size_t c = 0; c < evaluation_.exceptions->commits.size(); ++c) {
    budget_.Step(); const auto& commit = evaluation_.exceptions->commits[c];
    if (!view.forwarded_blocks[commit.block.value]) continue;
    Require(commit.count == 0, TreeFlowError::kSequence); committed_[c] = 1;
  }
}
void TreeEdgeFlow::ProtocolOwned(const ForOfEmissionView& view) {
  if(!evaluation_.phis)return;
  for(std::size_t b=0;b<evaluation_.phis->bundles.size();++b) {
    budget_.Step();const auto* id=std::get_if<analysis::EdgeId>(&evaluation_.phis->bundles[b].incoming);if(!id)continue;
    const auto& edge=graph_.edges[id->value];
    if(!view.close_blocks[edge.source.value] && !view.close_blocks[edge.target.value])continue;
    const auto placement = view.exit_copies.Placement(*id);
    if (placement == ForOfCopyPlacement::kAfterClose || placement == ForOfCopyPlacement::kStepSnapshot) {
      Require(visited_[b], TreeFlowError::kSequence);
      continue;
    }
    if (view.exit_copies.Suppresses(*id)) {
      Require(!visited_[b], TreeFlowError::kSequence);
    }
    // A normal ingress can own ordinary copies before the implicit close.
    // ConsumeImpl has already checked their exact edge and lexical position.
    if (placement == ForOfCopyPlacement::kOriginal && visited_[b] &&
        (edge.kind == analysis::FlowEdgeKind::kTaken || edge.kind == analysis::FlowEdgeKind::kFallthrough) &&
        !view.close_blocks[edge.source.value] && view.close_blocks[edge.target.value]) continue;
    Require(flow_.copies[b].expressions.empty() && flow_.copies[b].temporaries.empty(),TreeFlowError::kSequence);visited_[b]=1;
  }
  if(evaluation_.exceptions)for(std::size_t c=0;c<evaluation_.exceptions->commits.size();++c) {
    budget_.Step();const auto& commit=evaluation_.exceptions->commits[c];if(!view.close_blocks[commit.block.value])continue;
    Require(commit.count==0 || view.exit_copies.Private(commit.first),TreeFlowError::kSequence);committed_[c]=1;
  }
}
void TreeEdgeFlow::Finish() {
  for (const auto staged : shared_staged_) { budget_.Step(); Require(staged, TreeFlowError::kSequence); }
  for (const auto assignment : flow_.forwarded_stage_assignments) {
    budget_.Step(); Require(assignment.has_value(), TreeFlowError::kSequence);
  }
  for (const auto assignment : flow_.enumeration_step_assignments) {
    budget_.Step(); Require(assignment.has_value(), TreeFlowError::kSequence);
  }

  if (!evaluation_.phis) return;
  for (std::size_t i = 0; i < visited_.size(); ++i) {
    budget_.Step();
    if (visited_[i]) continue;
    const auto& bundle = evaluation_.phis->bundles[i];
    const auto* edge = std::get_if<analysis::EdgeId>(&bundle.incoming);
    // The verified control and value plans still own the original edge and
    // its phi inputs. An ordinary edge with no executable copy needs no
    // source assignment, even when a composed expression owns the corridor.
    Require(edge && graph_.edges[edge->value].kind != analysis::FlowEdgeKind::kException &&
        (!iteration_ || iteration_->exit_copies.Placement(*edge) == ForOfCopyPlacement::kOriginal) &&
        bundle.schedule.steps.empty() &&
        (!bundle.expression_input || !AssignmentProducer(evaluation_, *bundle.expression_input)) &&
        !StepPlan(edge), TreeFlowError::kSequence);
  }
  for (const auto visited : committed_) {
    budget_.Step(); Require(visited, TreeFlowError::kSequence);
  }
  for (std::uint32_t i = 0; i < flow_.catch_slots.size(); ++i) {
    budget_.Step();
    Require(flow_.catch_slots[i].has_value() != (iteration_ && iteration_->exit_copies.Private(CatchSlotId{i})),
        TreeFlowError::kSnapshot);
  }
  if (iteration_) {
    for (const auto assignment : flow_.for_of->step_assignments) {
      budget_.Step(); Require(assignment.has_value(), TreeFlowError::kSequence);
    }
    const auto& stage = iteration_->close_stages;
    for (std::uint32_t i = 0; i < stage.before.size(); ++i) {
      budget_.Step();
      if (const auto* site = iteration_->SourceStage(analysis::OpId{i}))
        Require(close_staged_[site->unit.value], TreeFlowError::kSequence);
    }
    for (std::size_t i = 0; i < stage.transfers.size(); ++i) {
      budget_.Step(); if (stage.transfers[i]) Require(close_staged_[i], TreeFlowError::kSequence);
    }
  }
  for (std::size_t i = 0; i < graph_.values.size(); ++i) {
    budget_.Step();
    const auto& value = graph_.values[i];
    const bool phi = (evaluation_.aliases.empty() || evaluation_.aliases[i] == analysis::ValueId{static_cast<std::uint32_t>(i)}) && value.life == analysis::ValueLife::kLive &&
        std::holds_alternative<analysis::PhiDefinition>(value.origin);
    const analysis::ValueId id{static_cast<std::uint32_t>(i)};
    Require(flow_.phis[i].has_value() == (phi && (!iteration_ || !iteration_->exit_copies.Private(id)) &&
        (!evaluation_.for_in || !evaluation_.for_in->values[i]) && !ForOfValue(evaluation_, id) &&
        (evaluation_.logical_values.empty() || !evaluation_.logical_values[i] ||
         SavedSelection(evaluation_, id) || SelectionCopyBinding(evaluation_, id))), TreeFlowError::kSnapshot);
  }
}
}  // namespace abcd::source
