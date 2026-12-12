// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "method_performance.h"
#include "numeric_update_recovery.h"
#include "binding_normalization.h"
#include "recovery_projection.h"
#include "expression_children.h"
#include "flow_kinds.h"
#include "exception_stage_recovery.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <new>
#include <limits>
#include <stdexcept>
namespace abcd::source {
namespace {
const TreeLiteral& Literal(const RecoveryExpressionInput& input,PrimitiveId id) {
  RequireTree(id.value<input.bindings.primitives.size(),TreeStructureError::kOwnership);
  return input.bindings.primitives[id.value];
}
FlowValueEquation Equation(const RecoveryExpressionInput& input,ExprId id) {
  if(const auto transport=input.bindings.transports[id.value])return FlowPrimitiveReference{transport->replacement};
  if(const auto replacement=input.bindings.replacements[id.value])return FlowExpressionValue{*replacement};
  if(const auto primitive=input.bindings.read_literals[id.value])return FlowPrimitiveReference{*primitive};
  if(input.bindings.read_sources[id.value])return FlowBindingValue{*input.bindings.read_sources[id.value]};
  auto equation=input.equations[id.value];
  if(const auto* read=std::get_if<FlowBindingValue>(&equation)) {
    if(const auto primitive=input.bindings.literals[read->binding.value])return FlowPrimitiveReference{*primitive};
    return FlowBindingValue{input.bindings.ReadBinding(read->binding)};
  }
  return equation;
}
void Apply(LegacyFlowProjection& projection,const RecoveryExpressionInput& input,const RecoveryExpressions& expressions) {
  const auto& plan=input.bindings;
  projection.initializers=plan.statements;projection.omitted=plan.omitted;
  projection.statement_values=plan.statement_values;
  projection.undefined_stores=plan.undefined_stores;projection.declaration_values=plan.declaration_values;
  projection.declaration_completions=plan.declaration_completions;
  projection.forwarded_values=plan.forwarded_values;projection.loop_declarations=plan.loop_declarations;
  projection.aliases=plan.aliases;projection.literals=plan.literals;
  projection.storage=plan.storage;projection.read_literals=plan.read_literals;
  projection.read_bindings=plan.read_bindings;projection.read_sources=plan.read_sources;
  projection.replacements=input.bindings.replacements;projection.transports=input.bindings.transports;
  projection.evaluations=expressions.evaluations;projection.normal_stores=expressions.normal_stores;
  projection.normal_bindings=expressions.bindings;projection.normal_kinds=expressions.kinds;
  projection.original=input.original;
}
std::size_t ExpressionBytes(const RecoveryExpressions& expressions) {
  // Capacities are allocations already admitted by Array. Sum only retained
  // expression facts, not the dependency traversal scratch released on return.
  return expressions.bindings.capacity()*sizeof(std::optional<SymbolId>)+
      expressions.literals.capacity()*sizeof(std::optional<PrimitiveId>)+
      expressions.roots.capacity()*sizeof(ExprId)+expressions.normal_stores.capacity()*sizeof(std::uint8_t)+
      expressions.evaluations.capacity()*sizeof(ExpressionEvaluation)+expressions.lexical.capacity()*sizeof(LexicalDependency)+
      expressions.kinds.capacity()*sizeof(analysis::ValueKinds);
}
std::vector<ExprId> DependencyOrder(const FunctionTree& tree,const RecoveryExpressionInput& input,
    TreeCheckBudget& budget, std::span<const std::uint32_t> canonical_ranks = {}) {
  enum class State : std::uint8_t {kUnseen,kPending,kDone};
  struct Visit {ExprId expression;bool finish=false;};
  std::vector<State> states;budget.Array(states,tree.expressions.size());
  auto& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<Visit> stack(&memory);
  std::vector<ExprId> order;budget.Array(order,tree.expressions.size());
  std::size_t count=0, rank=0;
  const auto push=[&](Visit next) {
    RequireTree(next.expression.value<states.size(),TreeStructureError::kOwnership);
    stack.push_back(next);
  };
  for(auto root:input.postorder) {
    budget.Step();
    push({root});
    while(!stack.empty()) {
      budget.Step();const auto visit=stack.back();stack.pop_back();auto& state=states[visit.expression.value];
      if(visit.finish){state=State::kDone;order[count++]=visit.expression;continue;}
      if(state==State::kDone)continue;
      RequireTree(state!=State::kPending,TreeStructureError::kOwnership);state=State::kPending;
      push({visit.expression,true});
      if(input.bindings.transports[visit.expression.value])continue;
      if(const auto replacement=input.bindings.replacements[visit.expression.value]) {
        push({*replacement});
      } else if(canonical_ranks.empty() || canonical_ranks[visit.expression.value]>rank) {
        // The unchanged inputs of the current canonical root already ran.
        // Visit actual dependencies when a replacement pulls an expression
        // forward, including an expression that was outside the old order.
        VisitExpressionChildren(tree,tree.expressions[visit.expression.value].expression,
            [&](ExprId child){budget.Step();push({child});});
      }
    }
    ++rank;
  }
  order.resize(count);return order;
}
}
std::optional<CanonicalRecoveryOrder> CanonicalRecoveryOrder::Verify(
    const FunctionTree& tree, std::span<const ExprId> order, TreeCheckBudget& budget) {
  RequireTree(tree.expressions.size() <= kAbsent && order.size() <= kAbsent && order.size() < SIZE_MAX,
              TreeStructureError::kResourceLimit);
  std::vector<std::uint32_t> ranks;
  budget.Array(ranks, tree.expressions.size());
  budget.Step(ranks.size());
  std::ranges::fill(ranks, kAbsent);
  std::vector<std::uint32_t> child_offsets;
  budget.Array(child_offsets, order.size()+1);
  auto& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<ExprId> edges(&memory);
  std::uint32_t rank = 0;
  for (const auto expression : order) {
    budget.Step();
    if (expression.value >= ranks.size() || ranks[expression.value] != kAbsent) return {};
    bool children_ready = true;
    VisitExpressionChildren(tree, tree.expressions[expression.value].expression, [&](ExprId child) {
      budget.Step();
      children_ready &= child.value < ranks.size() && ranks[child.value] != kAbsent;
      RequireTree(edges.size()<kAbsent,TreeStructureError::kResourceLimit);
      edges.push_back(child);
    });
    if (!children_ready) return {};
    ranks[expression.value] = rank++;
    child_offsets[rank] = static_cast<std::uint32_t>(edges.size());
  }
  std::vector<ExprId> children;
  budget.Array(children, edges.size());
  std::ranges::copy(edges,children.begin());
  return CanonicalRecoveryOrder(tree, order, std::move(ranks), std::move(child_offsets), std::move(children));
}
std::optional<std::span<const ExprId>> CanonicalRecoveryOrder::For(
    const FunctionTree& tree, const RecoveryExpressionInput& input, TreeCheckBudget& budget) const {
  if (!Matches(tree,input)) return {};
  std::size_t checked = 0;
  while (checked < ranks_.size()) {
    const auto replacement = input.bindings.replacements[checked];
    if (replacement && ranks_[checked] != kAbsent && !input.bindings.transports[checked] &&
        (replacement->value >= ranks_.size() || ranks_[replacement->value] >= ranks_[checked])) {
      budget.Step(checked + 1);
      return {};
    }
    ++checked;
  }
  budget.Step(checked);
  return order_;
}
bool CanonicalRecoveryOrder::MatchesTree(const FunctionTree& tree) const {
  return tree_ == &tree && value_ == tree.value_revision && cfg_ == tree.cfg_revision &&
      ranks_.size() == tree.expressions.size();
}
bool CanonicalRecoveryOrder::Matches(const FunctionTree& tree, const RecoveryExpressionInput& input) const {
  return MatchesTree(tree) &&
      order_.data() == input.postorder.data() && order_.size() == input.postorder.size() &&
      input.bindings.replacements.size() == ranks_.size() && input.bindings.transports.size() == ranks_.size();
}
std::vector<ExprId> CanonicalRecoveryOrder::Update(
    const FunctionTree& tree, const RecoveryExpressionInput& input, TreeCheckBudget& budget) const {
  const auto ranks = Matches(tree, input) ? std::span<const std::uint32_t>{ranks_} : std::span<const std::uint32_t>{};
  return DependencyOrder(tree, input, budget, ranks);
}
static std::span<const ExprId> PrepareExpressionOrder(const FunctionTree& tree,
    const RecoveryExpressionInput& input, TreeCheckBudget& budget, std::vector<ExprId>& storage) {
  if (input.canonical_order) {
    if (const auto canonical = input.canonical_order->For(tree, input, budget)) return *canonical;
    storage = input.canonical_order->Update(tree, input, budget);
  } else {
    storage = DependencyOrder(tree, input, budget);
  }
  return storage;
}
FlowValueEquation ProjectedRecoveryEquation(const RecoveryExpressionInput& input,ExprId id) {
  return Equation(input,id);
}
std::vector<std::uint8_t> IndexRetainedRecoverySubtrees(const FunctionTree& tree,
    const RecoveryExpressionInput& input, const RecoveryFlow& flow, TreeCheckBudget& budget) {
  const auto before = budget.ActiveBytes();
  std::vector<std::uint8_t> retained;
  budget.Array(retained, tree.expressions.size());
  if (!flow.original_evaluation_demand.empty()) {
    RequireTree(flow.original_evaluation_demand.size() == retained.size(), TreeStructureError::kOwnership);
    budget.Step(retained.size());
    std::ranges::copy(flow.original_evaluation_demand, retained.begin());
  }
  const auto mark = [&](ExprId expression) {
    RequireTree(expression.value < retained.size(), TreeStructureError::kOwnership);
    retained[expression.value] = 1;
  };
  const auto mark_point = [&](FlowPoint point) {
    RequireTree(point.value < flow.events.size(), TreeStructureError::kOwnership);
    const auto& event = flow.events[point.value];
    if (event.expression) mark(*event.expression);
    if (event.definition) {
      RequireTree(event.definition->value < flow.definitions.size(), TreeStructureError::kOwnership);
      if (const auto write = flow.definitions[event.definition->value].write) mark(*write);
    }
  };
  for (const auto& stage : flow.stage_boundaries) {
    budget.Step(); mark(stage.root); mark_point(stage.point);
  }
  for (const auto& stage : flow.result_stage_boundaries) {
    budget.Step(); mark_point(stage.point); mark_point(stage.result);
  }
  {
    std::vector<ExprId> rebuilt;
    const auto order = PrepareExpressionOrder(tree, input, budget, rebuilt);
    const auto* children = input.canonical_order && input.canonical_order->MatchesTree(tree) ?
        input.canonical_order : nullptr;
    for (const auto id : order) {
      budget.Step();
      if (retained[id.value] || input.bindings.transports[id.value]) continue;
      if (const auto replacement = input.bindings.replacements[id.value])
        retained[id.value] = retained[replacement->value];
      else VisitRecoveryChildren(tree, children, id, [&](ExprId child) {
        budget.Step(); retained[id.value] |= retained[child.value];
      });
    }
  }
  budget.Release(budget.ActiveBytes() - before - retained.capacity() * sizeof(retained[0]));
  return retained;
}
bool WritableRecoveryBinding(const FunctionTree& tree,SymbolId symbol) {
  const auto& binding=tree.symbols[symbol.value];
  if(binding.declaration==DeclarationKind::kConst)return false;
  switch(binding.kind) {
    case BindingKind::kLocal:case BindingKind::kCompilerTemporary:
    case BindingKind::kParameter:case BindingKind::kCatchParameter:return true;
    case BindingKind::kCapture:case BindingKind::kModule:case BindingKind::kFunctionSelf:return false;
    case BindingKind::kClassInner:
      RequireTree(bool(tree.class_scope), TreeStructureError::kBinding);
      return false;
    case BindingKind::kCaptureRequirement:
      throw TreeStructureError::kBinding;
  }
  throw TreeStructureError::kBinding;
}
static ExpressionEvaluation ProjectedEvaluation(const FunctionTree& tree, ExprId id,
    const RecoveryExpressionInput& input, std::span<const analysis::ValueKinds> kinds,
    std::span<const std::uint8_t> initialized, TreeCheckBudget& budget) {
  const auto& node = tree.expressions[id.value].expression;
  if (const auto* read = std::get_if<SymbolExpr>(&node);
      read && read->loading == analysis::ModuleLoading::kOrdinary &&
      read->domain == analysis::ModuleDomain::kOrdinary &&
      ((!initialized.empty() && initialized[id.value]) || input.bindings.ReadLiteral(id, read->symbol)))
    return ExpressionEvaluation::kInert;
  if (const auto* receiver = std::get_if<ThisExpr>(&node);
      receiver && receiver->owner == tree.owner && tree.callable != CallableKind::kDerivedConstructor &&
      !IsArrowCallable(tree.callable))
    return ExpressionEvaluation::kInert;
  if (const auto* object = std::get_if<ObjectExpr>(&node)) {
    // Spread copying owns its callbacks even when its source is an inert read.
    for (std::uint32_t p = 0; p < object->properties.count; ++p) {
      budget.Step();
      if (!tree.properties[object->properties.first + p].key) return ExpressionEvaluation::kRequired;
    }
  }
  return NormalValueEvaluation(node, kinds, kSourceResourceFailures);
}

static bool InitializedStore(const FunctionTree& tree, const TreeExpression& node, bool initialized) {
  const auto* assignment = std::get_if<AssignmentExpr>(&node);
  const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
  return initialized && target && WritableRecoveryBinding(tree, target->symbol);
}

// A binding identity is a successful completion value. A retained GetValue,
// write, conversion or exception still needs independent execution proof.
static void ComputeRecoveryValueIdentity(const FunctionTree& tree,
    const RecoveryExpressionInput& input, ExprId id, const FlowValueEquation& equation,
    RecoveryValueIdentities& identities) {
  const auto& node = tree.expressions[id.value].expression;
  auto& stored = identities.bindings;
  auto& literals = identities.literals;
  auto& result = stored[id.value];
  auto& literal = literals[id.value];
  const auto join = [&](ExprId left, ExprId right) -> std::optional<SymbolId> {
    return stored[left.value] == stored[right.value] ? stored[left.value] : std::nullopt;
  };
  if (const auto* read = std::get_if<SymbolExpr>(&node)) {
    literal=input.bindings.ReadLiteral(id,read->symbol);
    if (!literal) {
      result = input.bindings.ReadBinding(id,read->symbol);
    }
  } else if (const auto* assignment = std::get_if<AssignmentExpr>(&node)) {
    literal=literals[assignment->value.value];
    if (const auto* target = std::get_if<SymbolTarget>(&assignment->target);
        target && WritableRecoveryBinding(tree,target->symbol)) {
      result = input.bindings.Storage(target->symbol);
    }
  } else if (const auto* update = std::get_if<UpdateExpr>(&node)) {
    if (update->result == UpdateResult::kPrefix && WritableRecoveryBinding(tree,update->symbol)) result = input.bindings.Storage(update->symbol);
  } else if (const auto* sequence = std::get_if<SequenceExpr>(&node)) result = stored[sequence->right.value];
  else if (const auto* choice = std::get_if<ConditionalExpr>(&node)) result = join(choice->consequent, choice->alternate);
  else if (const auto* logical = std::get_if<LogicalExpr>(&node)) result = join(logical->left, logical->right);
  // ECMA-262 completion values: sequence/assignment forward a value;
  // conditional joins equal values or selects a known primitive condition;
  // logical selection uses ToBoolean/nullish, never user coercion. Unknown
  // operators/calls/updates/suspensions retain no primitive fact. Effects,
  // initialization and source ownership are still analyzed separately.
  std::visit([&](const auto& value) {
    using T=std::decay_t<decltype(value)>;
    if constexpr(std::is_same_v<T,FlowPrimitiveReference>)literal=value.primitive;
    else if constexpr(std::is_same_v<T,FlowExpressionValue>)literal=literals[value.expression.value];
    else if constexpr(std::is_same_v<T,FlowChoiceValue>) {
      const auto a=literals[value.consequent.value],b=literals[value.alternate.value];
      if(const auto condition=literals[value.condition.value]) {
        const auto selected=PrimitiveTruth(Literal(input,*condition),tree.texts)?value.consequent:value.alternate;
        literal=literals[selected.value];result=stored[selected.value];
      } else if(a&&b&&SamePrimitiveValue(Literal(input,*a),Literal(input,*b)))literal=a;
    } else if constexpr(std::is_same_v<T,FlowLogicalValue>) {
      if(const auto left=literals[value.left.value]) {
        bool right=false;
        switch(value.operation) {
          case TreeLogical::kAnd:right=PrimitiveTruth(Literal(input,*left),tree.texts);break;
          case TreeLogical::kOr:right=!PrimitiveTruth(Literal(input,*left),tree.texts);break;
          case TreeLogical::kNullish:right=PrimitiveNullish(Literal(input,*left));break;
        }
        literal=right?literals[value.right.value]:left;
        result=stored[(right?value.right:value.left).value];
      }
    } else static_assert(std::is_same_v<T,UnknownFlowValue>||std::is_same_v<T,FlowBindingValue>);
  },equation);
}

static RecoveryExpressions AnalyzeOrderedRecoveryExpressions(const FunctionTree& tree,
    const RecoveryExpressionInput& input, std::span<const ExprId> order,
    std::span<const std::uint8_t> initialized, TreeCheckBudget& budget,
    std::span<const std::uint8_t> retained) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionExpressions, true);
  const auto size=tree.expressions.size();
  RequireTree(input.equations.size()==size&&input.bindings.replacements.size()==size&&input.bindings.transports.size()==size&&
      (initialized.empty()||initialized.size()==size),TreeStructureError::kOwnership);
  RequireTree(input.normal_kinds.empty()||input.normal_kinds.size()==size,TreeStructureError::kOwnership);
  RequireTree(retained.empty()||retained.size()==size,TreeStructureError::kOwnership);
  const auto* children = input.canonical_order && input.canonical_order->MatchesTree(tree) ? input.canonical_order : nullptr;
  RecoveryExpressions facts;
  budget.Array(facts.bindings, tree.expressions.size());
  budget.Array(facts.literals, tree.expressions.size());
  budget.Array(facts.roots, tree.expressions.size());
  budget.Array(facts.normal_stores, tree.expressions.size());
  budget.Array(facts.evaluations, tree.expressions.size());
  budget.Array(facts.lexical,tree.expressions.size());
  budget.Array(facts.kinds,tree.expressions.size());
  auto& stored = facts.bindings;
  // All facts describe one unchanged projection. The analysis is const and
  // publishes no plan state; proposal/commit consumers own all mutations.
  // Replacement dependencies join canonical child dependencies. No original
  // arena or statement ordering is required for projected value facts.
  for (const auto id:order) {
    budget.Step();
    const auto& node = tree.expressions[id.value].expression;
    const bool required = !retained.empty() && retained[id.value];
    // Normal-completion fact: the result is still the value of this binding.
    // ECMA-262 assignment/prefix update write before returning that value;
    // comma forwards its right completion, and choice joins must agree.
    // Unknown calls/coercions/suspensions produce no fact. No effect moves,
    // and a throwing/TDZ RHS still executes before any projected outer store.
    // Consume projected dependency order, never arena order or a local syntax match.
    auto& result = stored[id.value];facts.roots[id.value]=id;
    auto& literal=facts.literals[id.value];
    auto& kinds=facts.kinds[id.value];
    kinds=!input.normal_kinds.empty()?input.normal_kinds[id.value]:
        NormalValueKinds(node,facts.kinds);
    if(const auto transport=input.bindings.transports[id.value]) {
      literal=transport->replacement;kinds=PrimitiveKinds(Literal(input,*literal));
      facts.evaluations[id.value]=required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
      facts.lexical[id.value]=LexicalDependency::kReferences;
      continue;
    }
    if (const auto replacement = input.bindings.replacements[id.value]) {
      facts.roots[id.value]=facts.roots[replacement->value];
      result = stored[replacement->value];
      literal=facts.literals[replacement->value];
      kinds=facts.kinds[replacement->value];
      facts.evaluations[id.value] = required ? ExpressionEvaluation::kRequired : facts.evaluations[replacement->value];
      facts.lexical[id.value]=facts.lexical[replacement->value];
      continue;
    }
    const auto equation=ProjectedRecoveryEquation(input,id);
    auto evaluation = required ? ExpressionEvaluation::kRequired :
        ProjectedEvaluation(tree, id, input, facts.kinds, initialized, budget);
    auto lexical=IntrinsicLexicalDependency(node);
    ComputeRecoveryValueIdentity(tree, input, id, equation, facts);
    if (!initialized.empty() && initialized[id.value])
      facts.normal_stores[id.value] = InitializedStore(tree, node, true);
    if(literal)kinds=PrimitiveKinds(Literal(input,*literal));
    else {
      if(const auto* value=std::get_if<FlowExpressionValue>(&equation))kinds=facts.kinds[value->expression.value];
    }
    // Normal domains belong to this projection's success definitions. Raw
    // operand domains cannot survive a changed producer merely because the
    // read occurrence is unchanged. GetValue/effect completion stay separate.
    VisitRecoveryChildren(tree, children, id, [&](ExprId child) {
      budget.Step(); if (facts.evaluations[child.value] == ExpressionEvaluation::kRequired)
        evaluation = ExpressionEvaluation::kRequired;
      switch(facts.lexical[child.value]) {
        case LexicalDependency::kReferences:break;
        case LexicalDependency::kCallableOwner:
          if(lexical==LexicalDependency::kReferences)lexical=LexicalDependency::kCallableOwner;
          break;
        case LexicalDependency::kEnclosingEnvironment:lexical=LexicalDependency::kEnclosingEnvironment;break;
      }
    });
    facts.evaluations[id.value] = evaluation;
    facts.lexical[id.value]=lexical;
  }
  return facts;
}
// The joint solve changes normal domains, initialization and required
// evaluation. Literal selections, value owners, binding identities and
// lexical dependencies depend only on the proposal and its expression order.
static void RefineRecoveryExpressions(const FunctionTree& tree, const RecoveryExpressionInput& input,
    std::span<const ExprId> order, std::span<const std::uint8_t> initialized,
    std::span<const std::uint8_t> retained, RecoveryExpressions& facts, TreeCheckBudget& budget) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionExpressions, true);
  RequireTree(initialized.size() == tree.expressions.size() &&
              input.normal_kinds.size() == tree.expressions.size() &&
              (retained.empty() || retained.size() == tree.expressions.size()), TreeStructureError::kOwnership);
  const auto* children = input.canonical_order && input.canonical_order->MatchesTree(tree) ? input.canonical_order : nullptr;
  for (const auto id : order) {
    budget.Step();
    const bool required = !retained.empty() && retained[id.value];
    auto& kinds = facts.kinds[id.value];
    auto& evaluation = facts.evaluations[id.value];
    if (const auto transport = input.bindings.transports[id.value]) {
      kinds = PrimitiveKinds(Literal(input, transport->replacement));
      evaluation = required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
      continue;
    }
    if (const auto replacement = input.bindings.replacements[id.value]) {
      kinds = facts.kinds[replacement->value];
      evaluation = required ? ExpressionEvaluation::kRequired : facts.evaluations[replacement->value];
      continue;
    }
    kinds = input.normal_kinds[id.value];
    evaluation = required ? ExpressionEvaluation::kRequired :
        ProjectedEvaluation(tree, id, input, facts.kinds, initialized, budget);
    const auto& node = tree.expressions[id.value].expression;
    facts.normal_stores[id.value] = InitializedStore(tree, node, initialized[id.value]);
    if (facts.literals[id.value]) kinds = PrimitiveKinds(Literal(input, *facts.literals[id.value]));
    else {
      const auto equation = ProjectedRecoveryEquation(input, id);
      if (const auto* forwarded = std::get_if<FlowExpressionValue>(&equation))
        kinds = facts.kinds[forwarded->expression.value];
    }
    if (evaluation == ExpressionEvaluation::kInert) VisitRecoveryChildren(tree, children, id, [&](ExprId child) {
      budget.Step();
      if (facts.evaluations[child.value] == ExpressionEvaluation::kRequired)
        evaluation = ExpressionEvaluation::kRequired;
    });
  }
}
RecoveryValueIdentities AnalyzeRecoveryValueIdentities(const FunctionTree& tree,
    const RecoveryExpressionInput& supplied, TreeCheckBudget& budget) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionExpressions, true);
  const auto size = tree.expressions.size();
  RequireTree(supplied.equations.size() == size &&
      supplied.bindings.replacements.size() == size &&
      supplied.bindings.transports.size() == size, TreeStructureError::kOwnership);
  auto input = supplied;
  const CanonicalBindingProjection normalized(tree.symbols.size(), input.bindings.aliases,
      input.bindings.storage, budget);
  input.bindings.aliases = normalized.Aliases();
  input.bindings.storage = normalized.Storage();
  std::vector<ExprId> built_order;
  const auto order = PrepareExpressionOrder(tree, input, budget, built_order);
  RecoveryValueIdentities identities;
  budget.Array(identities.bindings, size);
  budget.Array(identities.literals, size);
  for (const auto id : order) {
    budget.Step();
    if (const auto transport = input.bindings.transports[id.value]) {
      identities.literals[id.value] = transport->replacement;
    } else if (const auto replacement = input.bindings.replacements[id.value]) {
      identities.bindings[id.value] = identities.bindings[replacement->value];
      identities.literals[id.value] = identities.literals[replacement->value];
    } else {
      const auto equation = ProjectedRecoveryEquation(input, id);
      ComputeRecoveryValueIdentity(tree, input, id, equation, identities);
    }
  }
  return identities;
}
RecoveryExpressions AnalyzeRecoveryExpressions(const FunctionTree& tree,
    const RecoveryExpressionInput& input, std::span<const std::uint8_t> initialized,
    TreeCheckBudget& budget, std::span<const std::uint8_t> retained) {
  RequireTree(input.bindings.replacements.size() == tree.expressions.size() &&
      input.bindings.transports.size() == tree.expressions.size(), TreeStructureError::kOwnership);
  if (input.original) CheckOriginalFlow(tree, *input.original);
  std::vector<ExprId> built_order;
  const auto order = PrepareExpressionOrder(tree, input, budget, built_order);
  return AnalyzeOrderedRecoveryExpressions(tree, input, order, initialized, budget, retained);
}
std::variant<RecoveryProjection, UnpairedExceptionStages, TreeStructureError> TryPrepareRecoveryProjection(
    const FunctionTree& tree,LegacyFlowProjection projection,const RecoveryExpressionInput& supplied,
    analysis::SemanticBudget allowance) {
  try {
    // Only this bootstrap may attach a completed domain product. Accepting an
    // external span here would let a trial borrow another plan's type proof.
    const MethodPerformanceScope performance(MethodPhase::kRecoveryProjection, true);
    RequireTree(supplied.normal_kinds.empty(),TreeStructureError::kOwnership);
    TreeCheckBudget budget(allowance);RecoveryProjection result;auto input=supplied;
    const CanonicalBindingProjection normalized(tree.symbols.size(), input.bindings.aliases,
        input.bindings.storage, budget);
    input.bindings.aliases = normalized.Aliases();
    input.bindings.storage = normalized.Storage();
    std::size_t projection_bytes=budget.ActiveBytes();
    std::size_t peak=budget.Bytes();
    const auto remaining=[&](std::size_t live) {
      RequireTree(projection_bytes<=allowance.bytes&&live<=allowance.bytes-projection_bytes,TreeStructureError::kResourceLimit);
      return analysis::SemanticBudget{allowance.bytes-projection_bytes-live,budget.Remaining().work};
    };
    const auto charge=[&](std::size_t live,std::size_t bytes,std::uint64_t work) {
      RequireTree(bytes<=remaining(live).bytes,TreeStructureError::kResourceLimit);
      peak=std::max(peak,projection_bytes+live+bytes);budget.Step(work);
    };
    // These passes refine initialization and domains of one unchanged
    // expression plan. Its replacement/transport edges do not change.
    RequireTree(input.bindings.replacements.size() == tree.expressions.size() &&
        input.bindings.transports.size() == tree.expressions.size(), TreeStructureError::kOwnership);
    if (input.original) CheckOriginalFlow(tree, *input.original);
    TreeCheckBudget order_budget(remaining(0));
    std::vector<ExprId> built_order;
    const auto order = PrepareExpressionOrder(tree, input, order_budget, built_order);
    charge(0, order_budget.Bytes(), order_budget.Work());
    projection_bytes += built_order.capacity() * sizeof(ExprId);
    // Sequential scratch is released at these ownership boundaries. Every
    // phase is admitted against ALL simultaneously live output/scratch. Work
    // remains cumulative. Reporting cumulative freed bytes as retained storage
    // would exhaust the later printer without representing real peak memory.
    {
      TreeCheckBudget expression_budget(remaining(0));
      result.expressions=AnalyzeOrderedRecoveryExpressions(tree,input,order,{},expression_budget,{});
      charge(0,expression_budget.Bytes(),expression_budget.Work());
      Apply(projection,input,result.expressions);
      projection.canonical_bindings = &normalized;
      projection.canonical_order = input.canonical_order && input.canonical_order->MatchesTree(tree) ? input.canonical_order : nullptr;
      const auto live=ExpressionBytes(result.expressions);
      auto built=BuildRecoveryFlow(tree,projection,remaining(live));
      if(const auto* error=std::get_if<TreeStructureError>(&built))throw *error;
      result.flow=std::get<RecoveryFlow>(std::move(built));
      charge(live,result.flow.allocated_bytes,result.flow.work);

    }
    projection_bytes += ExpressionBytes(result.expressions);
    // Provider accounting is a conservative bound on its retained flow; using
    // it as the live charge includes all owned vectors and control metadata.
    const auto flow_bytes=result.flow.retained_bytes;
    FlowInitializationProgram initialization_program;
    {
      auto prepared=BuildFlowInitializationProgram(result.flow,remaining(flow_bytes));
      if(const auto* error=std::get_if<TreeStructureError>(&prepared))throw *error;
      initialization_program=std::get<FlowInitializationProgram>(std::move(prepared));
      charge(flow_bytes,initialization_program.allocated_bytes,initialization_program.work);
    }
    FlowNormalKinds domains;
    // Every projection solves initialization and source values against the
    // same executable completions. Original evidence refines proven raw
    // identities when present; its absence does not select another solver.
    {
      const auto reachability_bytes = initialization_program.reachability.Bytes();
      RequireTree(reachability_bytes <= initialization_program.retained_bytes,
                  TreeStructureError::kOwnership);
      initialization_program.retained_bytes -= reachability_bytes;
      const auto live = flow_bytes + initialization_program.retained_bytes;
      // Joint clauses keep the conservative graph's edge identity until the
      // solve finishes. Early compaction would invalidate their guards.
      {
        auto analyzed = BuildFlowValueStates(result.flow, remaining(live),
            reachability_bytes ? &initialization_program.reachability : nullptr);
        if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
        const auto value_states=std::get<FlowValueStates>(std::move(analyzed));
        charge(live,value_states.allocated_bytes,value_states.work);
        const auto typed_live=live+value_states.retained_bytes;
        // The joint solver owns the changing assignment table. It seeds
        // effects and store retention together from these definitions.
        const FlowEffectInput completion{result.expressions.evaluations,
            result.expressions.normal_stores,{},{}};
        auto typed=AnalyzeFlowNormalKinds(tree,result.flow,value_states,input,remaining(typed_live),&completion,&initialization_program);
        if(const auto* error=std::get_if<TreeStructureError>(&typed))throw *error;
        domains=std::get<FlowNormalKinds>(std::move(typed));
        charge(typed_live,domains.allocated_bytes,domains.work);
      }
    }
    initialization_program = {};
    const auto retained = flow_bytes;
    {
      budget.Step(result.flow.events.size()+result.flow.captured_inputs.size());
      RequireTree(domains.initialized_reads.size()==tree.expressions.size()&&domains.read_completions.size()==result.flow.events.size(),TreeStructureError::kOwnership);
      RequireTree(domains.original_effects.size()==result.flow.events.size(),TreeStructureError::kOwnership);
      for(std::size_t i=0;i<result.flow.events.size();++i) {
        result.flow.events[i].read_completion=domains.read_completions[i];
        result.flow.events[i].original_effect_valid=domains.original_effects[i];
      }
      RequireTree(domains.captured_inputs.size()==result.flow.captured_inputs.size(),TreeStructureError::kOwnership);
      for(std::size_t i=0;i<domains.captured_inputs.size();++i)result.flow.captured_inputs[i].kinds=domains.captured_inputs[i];
    }
    const auto domains_bytes=domains.expressions.capacity()*sizeof(analysis::ValueKinds)+domains.executable.capacity()*sizeof(std::uint8_t)+
        domains.truths.capacity()*sizeof(TruthDomains)+
        domains.initialized_reads.capacity()*sizeof(std::uint8_t)+domains.read_completions.capacity()*sizeof(FlowReadCompletion)+domains.original_effects.capacity()*sizeof(std::uint8_t)+
        domains.captured_inputs.capacity()*sizeof(analysis::ValueKinds);
    auto refined_input=input;refined_input.normal_kinds=domains.expressions;
    TreeCheckBudget expression_budget(remaining(retained+domains_bytes));
    // The joint solve can exclude a throw without discharging the physical
    // occurrence consumed by an original handler/close correspondence.
    RefineRecoveryExpressions(tree,refined_input,order,domains.initialized_reads,
        result.flow.original_evaluation_demand,result.expressions,expression_budget);
    result.initialized_reads = std::move(domains.initialized_reads);
    charge(retained+domains_bytes,expression_budget.Bytes(),expression_budget.Work());
    std::copy(result.expressions.kinds.begin(),result.expressions.kinds.end(),result.flow.normal_kinds.begin());
    const auto live=retained+domains_bytes;
    auto refined=RefineRecoveryFlowEffects(result.flow,tree,result.expressions.evaluations,
        result.expressions.normal_stores,remaining(live),domains.executable);
    if(const auto* error=std::get_if<TreeStructureError>(&refined))throw *error;
    const auto& refinement=std::get<FlowRefinement>(refined);charge(live,refinement.allocated_bytes,refinement.work);
    TreeCheckBudget stage_budget(remaining(live));
    // Only the joint solve can retire TDZ/conversion exits. Correspondence was
    // checked before it ran; execution count consumes these same-revision
    // solved completions, never raw opcode effects or caller-supplied masks.
    VerifyNumericUpdateRecovery(tree,result.flow,stage_budget);
    const bool stages_match = ExceptionStageCountsMatch(result.flow, stage_budget);
    charge(live,stage_budget.Bytes(),stage_budget.Work());
    if (!stages_match)
      return UnpairedExceptionStages{peak, budget.Work(), result.flow.events.size(), result.flow.ActiveEdgeCount()};
    result.flow.normal_truths=std::move(domains.truths);
    result.flow.allocated_bytes+=result.flow.normal_truths.capacity()*sizeof(TruthDomains);
    result.flow.retained_bytes+=result.flow.normal_truths.capacity()*sizeof(TruthDomains);
    result.retained_bytes=result.flow.retained_bytes+ExpressionBytes(result.expressions)+
        result.initialized_reads.capacity()*sizeof(std::uint8_t);
    RequireTree(result.retained_bytes<=peak,TreeStructureError::kOwnership);
    result.allocated_bytes=peak;result.work=budget.Work();return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
std::variant<RecoveryProjection,TreeStructureError> PrepareRecoveryProjection(
    const FunctionTree& tree, LegacyFlowProjection projection, const RecoveryExpressionInput& input,
    analysis::SemanticBudget budget) {
  auto prepared = TryPrepareRecoveryProjection(tree, projection, input, budget);
  if (const auto* error = std::get_if<TreeStructureError>(&prepared)) return *error;
  if (std::holds_alternative<UnpairedExceptionStages>(prepared)) return TreeStructureError::kOwnership;
  return std::get<RecoveryProjection>(std::move(prepared));
}
}  // namespace abcd::source
