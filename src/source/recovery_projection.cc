// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "method_performance.h"
#include "numeric_update_recovery.h"
#include "binding_normalization.h"
#include "recovery_projection.h"
#include "method_recovery.h"
#include "expression_children.h"
#include "flow_kinds.h"
#include "flow_kind_scratch.h"
#include "exception_stage_recovery.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <new>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>
namespace abcd::source {
namespace {
const TreeLiteral& Literal(const RecoveryExpressionInput& input,PrimitiveId id) {
  RequireTree(id.value<input.bindings.primitives.size(),TreeStructureError::kOwnership);
  return input.bindings.primitives[id.value];
}
template<class Override>
void VisitEquationOverride(const RecoveryExpressionInput& input, ExprId id, Override apply) {
  const auto& plan = input.bindings;
  if (const auto transport = plan.transports[id.value]) return apply(FlowPrimitiveReference{transport->replacement});
  if (const auto replacement = plan.replacements[id.value]) return apply(FlowExpressionValue{*replacement});
  if (const auto primitive = plan.read_literals[id.value]) return apply(FlowPrimitiveReference{*primitive});
  if (const auto source = plan.read_sources[id.value]) return apply(FlowBindingValue{*source});
  if (const auto* read = std::get_if<FlowBindingValue>(&input.equations[id.value])) {
    RequireTree(read->binding.value < plan.literals.size(), TreeStructureError::kOwnership);
    if (const auto primitive = plan.literals[read->binding.value]) return apply(FlowPrimitiveReference{*primitive});
    const auto binding = plan.ReadBinding(read->binding);
    if (binding != read->binding) apply(FlowBindingValue{binding});
  }
}
void Apply(LegacyFlowProjection& projection,const RecoveryExpressionInput& input,const RecoveryProjection& result) {
  const auto& expressions = result.expressions;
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
  projection.normal_bindings=expressions.bindings;projection.normal_kinds=result.flow.normal_kinds;
  projection.original=input.original;
}
std::vector<ExprId> DependencyOrder(const FunctionTree& tree,const RecoveryExpressionInput& input,
    const CanonicalRecoveryOrder* canonical = nullptr, std::vector<ExprId> order = {}) {
  enum class State : std::uint8_t {kUnseen,kPending,kDone};
  struct Visit {ExprId expression;bool finish=false;};
  PhaseArena memory;
  std::pmr::vector<State> states(tree.expressions.size(), &memory);
  std::pmr::vector<Visit> stack(&memory);
  order.clear();
  order.reserve(std::min(input.postorder.size(), tree.expressions.size()));
  const auto push=[&](Visit next) {
    RequireTree(next.expression.value<states.size(),TreeStructureError::kOwnership);
    stack.push_back(next);
  };
  for(auto root:input.postorder) {
    if (canonical) {
      // The stack is drained between roots. Every syntax child of this
      // ranked root already ran, including those pulled forward by edits.
      if (states[root.value] == State::kDone) continue;
      if (input.bindings.transports[root.value] || !input.bindings.replacements[root.value]) {
        states[root.value] = State::kDone;
        order.push_back(root);
        continue;
      }
    }
    push({root});
    while(!stack.empty()) {
      const auto visit=stack.back();stack.pop_back();auto& state=states[visit.expression.value];
      if(visit.finish){state=State::kDone;order.push_back(visit.expression);continue;}
      if(state==State::kDone)continue;
      RequireTree(state!=State::kPending,TreeStructureError::kOwnership);state=State::kPending;
      push({visit.expression,true});
      if(input.bindings.transports[visit.expression.value])continue;
      if(const auto replacement=input.bindings.replacements[visit.expression.value]) {
        push({*replacement});
      } else {
        // Pulled-forward nodes borrow the checked CSR. Unranked nodes
        // still expand their syntax and undergo the same cycle checks.
        VisitRecoveryChildren(tree, canonical, visit.expression, [&](ExprId child) { push({child}); });
      }
    }
  }
  return order;
}
}
std::optional<CanonicalRecoveryOrder> CanonicalRecoveryOrder::Verify(
    const FunctionTree& tree, std::span<const ExprId> order) {
  RequireTree(tree.expressions.size() <= kAbsent && order.size() <= kAbsent && order.size() < SIZE_MAX,
              TreeStructureError::kResourceLimit);
  std::vector<std::uint32_t> ranks(tree.expressions.size(), kAbsent);
  std::vector<std::uint32_t> child_offsets;
  child_offsets.reserve(order.size() + 1);
  child_offsets.push_back(0);
  PhaseArena memory;
  std::pmr::vector<ExprId> edges(&memory);
  std::uint32_t rank = 0;
  for (const auto expression : order) {
    if (expression.value >= ranks.size() || ranks[expression.value] != kAbsent) return {};
    bool children_ready = true;
    VisitExpressionChildren(tree, tree.expressions[expression.value].expression, [&](ExprId child) {
      children_ready &= child.value < ranks.size() && ranks[child.value] != kAbsent;
      RequireTree(edges.size()<kAbsent,TreeStructureError::kResourceLimit);
      edges.push_back(child);
    });
    if (!children_ready) return {};
    ranks[expression.value] = rank++;
    child_offsets.push_back(static_cast<std::uint32_t>(edges.size()));
  }
  std::vector<ExprId> children(edges.begin(), edges.end());
  return CanonicalRecoveryOrder(tree, order, std::move(ranks), std::move(child_offsets), std::move(children));
}
std::optional<std::span<const ExprId>> CanonicalRecoveryOrder::For(
    const FunctionTree& tree, const RecoveryExpressionInput& input) const {
  if (!Matches(tree,input)) return {};
  for (std::uint32_t i = 0; i < ranks_.size(); ++i) {
    const auto replacement = input.bindings.replacements[i];
    if (replacement && !input.bindings.transports[i] && !AllowsReplacement(ExprId{i}, *replacement)) return {};
  }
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
    const FunctionTree& tree, const RecoveryExpressionInput& input) const {
  return DependencyOrder(tree, input, Matches(tree, input) ? this : nullptr);
}
static std::span<const ExprId> PrepareExpressionOrder(const FunctionTree& tree,
    const RecoveryExpressionInput& input, std::vector<ExprId>& storage) {
  if (input.canonical_order) {
    if (const auto canonical = input.canonical_order->For(tree, input)) return *canonical;
    storage = input.canonical_order->Update(tree, input);
  } else {
    storage = DependencyOrder(tree, input);
  }
  return storage;
}
FlowValueEquation ProjectedRecoveryEquation(const RecoveryExpressionInput& input,ExprId id) {
  auto equation = input.equations[id.value];
  VisitEquationOverride(input, id, [&](auto changed) { equation = changed; });
  return equation;
}
ProjectionEquations::ProjectionEquations(const FunctionTree& tree, const RecoveryExpressionInput& source,
                                         FlowKindScratch& workspace)
    : input(source), scratch(workspace), tree_(tree) {
  const auto count = tree.expressions.size();
  const auto& plan = input.bindings;
  RequireTree(input.equations.size() == count && plan.replacements.size() == count &&
      plan.transports.size() == count && plan.read_literals.size() == count &&
      plan.read_sources.size() == count, TreeStructureError::kOwnership);
  RequireTree(count <= std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
  if (input.canonical_order && input.canonical_order->Matches(tree, input))
    canonical_ = input.canonical_order;
  // The input is immutable for this synchronous solve. Only a proposal
  // that actually overrides a row needs its own contiguous equation table.
  for (std::uint32_t i = 0; i < count; ++i) {
    VisitEquationOverride(input, ExprId{i}, [&](auto changed) {
      // Only effective replacements add dependencies. Transport overrides
      // already took precedence in VisitEquationOverride. A syntax alias
      // from the base equation never enters this callback.
      if constexpr (std::is_same_v<decltype(changed), FlowExpressionValue>) {
        if (canonical_ && !reorder_ && !canonical_->AllowsReplacement(ExprId{i}, changed.expression))
          reorder_ = true;
      }
      if (rows_.empty()) {
        if (input.method && input.method->Matches(tree, input)) {
          owner_ = &input.method->overlay;
          rows_.swap(owner_->rows);
          changed_.swap(owner_->changed);
        } else {
          rows_.swap(scratch.equations);
        }
        if (!owner_ || rows_.empty()) rows_.assign(input.equations.begin(), input.equations.end());
      }
      if (input.method) changed_.push_back(ExprId{i});
      rows_[i] = changed;
    });
  }
}
std::span<const FlowValueEquation> ProjectionEquations::Rows() const {
  return rows_.empty() ? input.equations : std::span<const FlowValueEquation>{rows_};
}
std::span<const ExprId> ProjectionEquations::Order() {
  if (input.postorder.empty() || (canonical_ && !reorder_)) return input.postorder;
  if (rebuilt_.empty())
    rebuilt_ = DependencyOrder(tree_, input, canonical_, std::move(scratch.rebuilt_order));
  return rebuilt_;
}
ProjectionEquations::~ProjectionEquations() {
  if (rebuilt_.capacity() > scratch.rebuilt_order.capacity()) {
    rebuilt_.clear();
    rebuilt_.swap(scratch.rebuilt_order);
  }
  if (rows_.empty()) return;
  if (owner_) {
    // Roll back only the overrides. If construction threw, the detached
    // vectors died with the incomplete object and the next trial starts cold.
    for (const auto id : changed_) rows_[id.value] = input.equations[id.value];
    changed_.clear();
    rows_.swap(owner_->rows);
    changed_.swap(owner_->changed);
  } else {
    rows_.clear();
    rows_.swap(scratch.equations);
  }
}
void IndexRetainedRecoverySubtrees(const FunctionTree& tree, const RecoveryExpressionInput& input,
    const RecoveryFlow& flow, std::pmr::vector<std::uint8_t>& retained) {
  const auto& demand = flow.original_evaluation_demand;
  if (demand.empty()) {
    retained.assign(tree.expressions.size(), 0);
  } else {
    RequireTree(demand.size() == tree.expressions.size(), TreeStructureError::kOwnership);
    retained.assign(demand.begin(), demand.end());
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
    mark(stage.root); mark_point(stage.point);
  }
  for (const auto& stage : flow.result_stage_boundaries) {
    mark_point(stage.point); mark_point(stage.result);
  }
  {
    std::vector<ExprId> rebuilt;
    const auto order = PrepareExpressionOrder(tree, input, rebuilt);
    const auto* children = input.canonical_order && input.canonical_order->MatchesTree(tree) ?
        input.canonical_order : nullptr;
    for (const auto id : order) {
      if (retained[id.value] || input.bindings.transports[id.value]) continue;
      if (const auto replacement = input.bindings.replacements[id.value])
        retained[id.value] = retained[replacement->value];
      else VisitRecoveryChildren(tree, children, id, [&](ExprId child) {
        retained[id.value] |= retained[child.value];
      });
    }
  }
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
using MethodRecovery = analysis::MethodAnalysisContext::Recovery;

static ExpressionEvaluation ProjectedEvaluation(const FunctionTree& tree, ExprId id,
    const RecoveryExpressionInput& input, std::span<const analysis::ValueKinds> kinds,
    std::span<const std::uint8_t> initialized, MethodRecovery* method) {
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
      if (!tree.properties[object->properties.first + p].key) return ExpressionEvaluation::kRequired;
    }
  }
  if (method) return method->intrinsics.Resolve(tree, id, kinds, kSourceResourceFailures).Evaluation();
  return NormalValueEvaluation(node, kinds, kSourceResourceFailures);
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


static MethodRecovery::Node ExpressionNode(const FunctionTree& tree, const RecoveryExpressionInput& input,
                                           ExprId id, const FlowValueEquation& equation) {
  const auto& plan = input.bindings;
  if (const auto transport = plan.transports[id.value]) return transport->replacement;
  if (const auto replacement = plan.replacements[id.value]) return *replacement;
  MethodRecovery::BindingInputs key;
  key.override_source = plan.read_sources[id.value];
  const auto& node = tree.expressions[id.value].expression;
  if (const auto* read = std::get_if<SymbolExpr>(&node)) {
    key.literal = plan.ReadLiteral(id, read->symbol);
    if (!key.literal) key.binding = plan.ReadBinding(id, read->symbol);
  } else if (const auto* assignment = std::get_if<AssignmentExpr>(&node)) {
    if (const auto* target = std::get_if<SymbolTarget>(&assignment->target))
      key.binding = plan.Storage(target->symbol);
  } else if (const auto* update = std::get_if<UpdateExpr>(&node)) {
    key.binding = plan.Storage(update->symbol);
  }
  // The planner's fixed instruction equations name syntax children. A
  // literal override on a non-read is also a changed transfer.
  if (const auto* primitive = std::get_if<FlowPrimitiveReference>(&equation))
    key.literal = primitive->primitive;
  return key;
}

static void AnalyzeOrderedRecoveryExpressions(const FunctionTree& tree,
    RecoveryExpressionFacts& facts, std::vector<analysis::ValueKinds>& domains,
    const RecoveryExpressionInput& input, std::span<const ExprId> order,
    std::span<const std::uint8_t> initialized, std::span<const std::uint8_t> retained,
    std::span<const FlowValueEquation> resolved = {},
    const RecoveryExpressionStructure* declaration_base = nullptr,
    MethodRecovery* method = nullptr) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionExpressions, true);
  const auto size=tree.expressions.size();
  RequireTree(input.equations.size()==size&&input.bindings.replacements.size()==size&&input.bindings.transports.size()==size&&
      (initialized.empty()||initialized.size()==size),TreeStructureError::kOwnership);
  RequireTree(input.normal_kinds.empty()||input.normal_kinds.size()==size,TreeStructureError::kOwnership);
  RequireTree(retained.empty()||retained.size()==size,TreeStructureError::kOwnership);
  const auto* children = input.canonical_order && input.canonical_order->MatchesTree(tree) ? input.canonical_order : nullptr;
  // Only the bootstrap is incremental. An executable-edge or TDZ result
  // from a prior candidate is never an input to the joint solve.
  if (!method || !children || order.data() != method->canonical.data() || order.size() != method->canonical.size() ||
      resolved.size() != size || !initialized.empty() || !retained.empty() || !input.normal_kinds.empty())
    method = nullptr;
  auto* delta = method && method->base ? &method->candidate : nullptr;
  std::optional<MethodRecovery::Base> building;
  if (delta) {
    delta->Begin(size);
    declaration_base = nullptr;
  } else if (method) {
    building.emplace(method->original_graph.results.get_allocator().resource());
    building->rows.reserve(order.size());
  }
  // A full canonical order contains every occurrence once and precedes
  // each user with its effective inputs. Only these three output columns
  // are written on every path. Partial orders must default uncovered rows.
  if (!method || order.size() != size) {
    facts.roots.clear();
    facts.lexical.clear();
    facts.evaluations.clear();
  }
  if (declaration_base) {
    RequireTree(declaration_base->bindings.size() == size && declaration_base->literals.size() == size &&
                declaration_base->roots.size() == size && declaration_base->lexical.size() == size,
                TreeStructureError::kOwnership);
    static_cast<RecoveryExpressionStructure&>(facts) = *declaration_base;
  } else {
    facts.bindings.resize(size);
    facts.literals.resize(size);
    facts.roots.resize(size);
    facts.lexical.resize(size);
  }
  facts.normal_stores.resize(tree.expressions.size());
  facts.evaluations.resize(tree.expressions.size());
  domains.assign(size, analysis::ValueKinds{});
  auto& stored = facts.bindings;
  // All facts describe one unchanged projection. The analysis is const and
  // publishes no plan state; proposal/commit consumers own all mutations.
  // Replacement dependencies join canonical child dependencies. No original
  // arena or statement ordering is required for projected value facts.
  std::size_t rank = 0;
  for (const auto id:order) {
    if (delta) {
      const auto i = id.value;
      const auto key = ExpressionNode(tree, input, id, resolved[i]);
      const auto& row = method->base->rows[rank++];
      const bool edited = key != row.key;
      if (edited) {
        using Bindings = MethodRecovery::BindingInputs;
        const auto* before = std::get_if<Bindings>(&row.key);
        const auto* after = std::get_if<Bindings>(&key);
        if (!before || !after) delta->changed_edges.push_back(id);
        // Switching to an override also removes any original binding.
        // Two overrides have no binding inputs, even if their tags differ.
        if ((before ? *before : Bindings{}) != (after ? *after : Bindings{}))
          delta->changed_bindings.push_back(id);
      }
      if (!edited && !delta->affected[i]) {
        facts.bindings[i] = row.binding;
        facts.literals[i] = row.literal;
        facts.roots[i] = row.root;
        facts.lexical[i] = row.lexical;
        facts.evaluations[i] = row.evaluation;
        domains[i] = row.kinds;
        continue;
      }
      delta->Mark(id);
      method->base->VisitParents(row, [&](ExprId parent) { delta->Mark(parent); });
    }
    const auto& node = tree.expressions[id.value].expression;
    const auto publish_base = [&] {
      if (!building) return;
      const auto i = id.value;
      if (std::holds_alternative<MemberExpr>(node) || std::holds_alternative<DeleteExpr>(node))
        ++building->property_sites;
      else if (const auto* assignment = std::get_if<AssignmentExpr>(&node))
        building->property_sites += std::holds_alternative<MemberTarget>(assignment->target);
      else if (std::holds_alternative<MemberMutationExpr>(node))
        building->property_sites += 2;
      building->rows.push_back({ExpressionNode(tree, input, id, resolved[i]),
          facts.bindings[i], facts.literals[i], facts.roots[i], facts.lexical[i],
          facts.evaluations[i], domains[i], false, {}});
    };
    const bool required = !retained.empty() && retained[id.value];
    // Normal-completion fact: the result is still the value of this binding.
    // ECMA-262 assignment/prefix update write before returning that value;
    // comma forwards its right completion, and choice joins must agree.
    // Unknown calls/coercions/suspensions produce no fact. No effect moves,
    // and a throwing/TDZ RHS still executes before any projected outer store.
    // Consume projected dependency order, never arena order or a local syntax match.
    auto& result = stored[id.value];facts.roots[id.value]=id;
    auto& literal=facts.literals[id.value];
    auto& kinds=domains[id.value];
    kinds=!input.normal_kinds.empty()?input.normal_kinds[id.value]:
        NormalValueKinds(node,domains);
    if(const auto transport=input.bindings.transports[id.value]) {
      literal=transport->replacement;kinds=PrimitiveKinds(Literal(input,*literal));
      facts.evaluations[id.value]=required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
      facts.lexical[id.value]=LexicalDependency::kReferences;
      publish_base();
      continue;
    }
    if (const auto replacement = input.bindings.replacements[id.value]) {
      // The base tracks the effective producer, not the masked children.
      // A changed producer always changes the key and forces recomputation.
      if (building) {
        const auto source = children->Rank(*replacement);
        RequireTree(source && *source < building->rows.size(), TreeStructureError::kOwnership);
        building->Connect(*source, id);
      }
      facts.roots[id.value]=facts.roots[replacement->value];
      result = stored[replacement->value];
      literal=facts.literals[replacement->value];
      kinds=domains[replacement->value];
      facts.evaluations[id.value] = required ? ExpressionEvaluation::kRequired : facts.evaluations[replacement->value];
      facts.lexical[id.value]=facts.lexical[replacement->value];
      publish_base();
      continue;
    }
    const auto equation = resolved.empty() ? ProjectedRecoveryEquation(input,id) : resolved[id.value];
    auto evaluation = required ? ExpressionEvaluation::kRequired :
        ProjectedEvaluation(tree, id, input, domains, initialized, method);
    auto lexical = declaration_base ? facts.lexical[id.value] : IntrinsicLexicalDependency(node);
    if (!declaration_base) ComputeRecoveryValueIdentity(tree, input, id, equation, facts);
    if (!initialized.empty() && initialized[id.value])
      facts.normal_stores[id.value] = InitializedStore(tree, node, true);
    if(literal)kinds=PrimitiveKinds(Literal(input,*literal));
    else {
      if(const auto* value=std::get_if<FlowExpressionValue>(&equation))kinds=domains[value->expression.value];
    }
    // Normal domains belong to this projection's success definitions. Raw
    // operand domains cannot survive a changed producer merely because the
    // read occurrence is unchanged. GetValue/effect completion stay separate.
    VisitRecoveryChildren(tree, children, id, [&](ExprId child) {
      if (building) {
        // Canonical children have already published their rows. Overrides
        // bypass this visit and therefore never borrow a syntax dependency.
        const auto child_rank = children->Rank(child);
        RequireTree(child_rank && *child_rank < building->rows.size(), TreeStructureError::kOwnership);
        building->Connect(*child_rank, id);
      }
      if (facts.evaluations[child.value] == ExpressionEvaluation::kRequired)
        evaluation = ExpressionEvaluation::kRequired;
      if (declaration_base) return;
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
    publish_base();
  }
  if (building) {
    method->candidate.Begin(size);
    method->base.emplace(std::move(*building));
  }
}
// The joint solve changes normal domains, initialization and required
// evaluation. Literal selections, value owners, binding identities and
// lexical dependencies depend only on the proposal and its expression order.
static void RefineRecoveryExpressions(const FunctionTree& tree, const RecoveryExpressionInput& input,
    std::span<const ExprId> order, std::span<const std::uint8_t> initialized,
    std::span<const std::uint8_t> retained, RecoveryExpressionFacts& facts,
    std::span<const FlowValueEquation> equations, RecoveryFlow& flow,
    const FlowNormalKinds& solution, const SolvedEventProofs& proofs) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionExpressions, true);
  RequireTree(initialized.size() == tree.expressions.size() &&
              input.normal_kinds.size() == tree.expressions.size() &&
              (retained.empty() || retained.size() == tree.expressions.size()), TreeStructureError::kOwnership);
  const auto* children = input.canonical_order && input.canonical_order->MatchesTree(tree) ? input.canonical_order : nullptr;
  // The base comparison certifies syntax, read bindings and overrides.
  // A producer that re-solves to the same domain and retention stops the
  // dirty closure here. Current edge/TDZ decisions are always supplied.
  auto* method = input.method;
  if (!method || !method->base || !children || order.data() != method->canonical.data() ||
      order.size() != method->canonical.size()) method = nullptr;
  bool warm = false;
  if (method) {
    warm = std::exchange(method->refinement.ready, false);
    method->refinement.rows.resize(tree.expressions.size());
  }
  // Even shared inputs only touch the reverse index on an output delta.
  std::size_t rank = 0;
  for (const auto id : order) {
    const auto* base = method ? &method->base->rows[rank++] : nullptr;
    const bool required = !retained.empty() && retained[id.value];
    auto& kinds = flow.normal_kinds[id.value];
    auto& evaluation = facts.evaluations[id.value];
    auto* row = method ? &method->refinement.rows[id.value] : nullptr;
    const bool canonical = method && !method->candidate.affected[id.value];
    const bool init = initialized[id.value] != 0;
    if (const auto transport = input.bindings.transports[id.value]) {
      kinds = PrimitiveKinds(Literal(input, transport->replacement));
      evaluation = required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
    } else if (const auto replacement = input.bindings.replacements[id.value]) {
      kinds = flow.normal_kinds[replacement->value];
      evaluation = required ? ExpressionEvaluation::kRequired : facts.evaluations[replacement->value];
    } else {
      kinds = input.normal_kinds[id.value];
      const bool reuse = warm && canonical && row->canonical && !row->child_changed &&
          row->initialized == init && row->retained == required;
      if (reuse) {
        evaluation = row->required ? ExpressionEvaluation::kRequired : ExpressionEvaluation::kInert;
        facts.normal_stores[id.value] = row->normal_store;
      } else {
        evaluation = required ? ExpressionEvaluation::kRequired :
            ProjectedEvaluation(tree, id, input, flow.normal_kinds, initialized, method);
        facts.normal_stores[id.value] = InitializedStore(tree, tree.expressions[id.value].expression, init);
        if (evaluation == ExpressionEvaluation::kInert) VisitRecoveryChildren(tree, children, id, [&](ExprId child) {
          if (facts.evaluations[child.value] == ExpressionEvaluation::kRequired)
            evaluation = ExpressionEvaluation::kRequired;
        });
      }
      if (facts.literals[id.value]) kinds = PrimitiveKinds(Literal(input, *facts.literals[id.value]));
      else if (const auto* forwarded = std::get_if<FlowExpressionValue>(&equations[id.value]))
        kinds = flow.normal_kinds[forwarded->expression.value];
    }
    if (row) {
      const bool keep = evaluation == ExpressionEvaluation::kRequired;
      if (warm && (row->kinds != kinds || row->required != keep)) {
        method->base->VisitParents(*base, [&](ExprId parent) {
          method->refinement.rows[parent.value].child_changed = true;
        });
      }
      *row = {kinds, canonical, init, required, facts.normal_stores[id.value] != 0, keep, false,
              !input.bindings.transports[id.value] && !input.bindings.replacements[id.value], false, solution.truths[id.value]};
      if (canonical && init && std::holds_alternative<FlowBindingValue>(equations[id.value]) &&
          id.value < flow.actions.size() && flow.actions[id.value]) {
        const auto& action = *flow.actions[id.value];
        const auto& event = flow.events[action.before.value];
        const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[id.value].expression);
        if (symbol && symbol->loading == analysis::ModuleLoading::kOrdinary &&
            event.kind == FlowEventKind::kRead && event.expression == id && !event.definition &&
            !event.carried_intrinsic && !event.input && !event.initialized_receiver_read &&
            solution.reached[action.before.value] && proofs.Read(action.before.value) == FlowReadCompletion::kInitialized) {
          row->read = true;
        }
      }
    }
  }
  if (method) method->refinement.ready = true;
}
RecoveryValueIdentities AnalyzeRecoveryValueIdentities(const FunctionTree& tree,
    const RecoveryExpressionInput& supplied) {
  const MethodPerformanceScope performance(MethodPhase::kProjectionExpressions, true);
  const auto size = tree.expressions.size();
  RequireTree(supplied.equations.size() == size &&
      supplied.bindings.replacements.size() == size &&
      supplied.bindings.transports.size() == size, TreeStructureError::kOwnership);
  auto input = supplied;
  const CanonicalBindingProjection normalized(tree.symbols.size(), input.bindings.aliases,
      input.bindings.storage);
  input.bindings.aliases = normalized.Aliases();
  input.bindings.storage = normalized.Storage();
  std::vector<ExprId> built_order;
  const auto order = PrepareExpressionOrder(tree, input, built_order);
  RecoveryValueIdentities identities;
  identities.bindings.resize(size);
  identities.literals.resize(size);
  for (const auto id : order) {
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
    std::span<const std::uint8_t> retained) {
  RequireTree(input.bindings.replacements.size() == tree.expressions.size() &&
      input.bindings.transports.size() == tree.expressions.size(), TreeStructureError::kOwnership);
  if (input.original) CheckOriginalFlow(tree, *input.original);
  std::vector<ExprId> built_order;
  const auto order = PrepareExpressionOrder(tree, input, built_order);
  RecoveryExpressions result;
  AnalyzeOrderedRecoveryExpressions(tree, result, result.kinds, input, order, initialized, retained);
  return result;
}
namespace {
// The value solve follows edges from conservative reachable sources. Full
// liveness follows every active edge. Both forests depend only on sole
// predecessors, scope boundaries and writes, never on refined callback ranks.
bool PreservesBindingPaths(const RecoveryFlow& flow, const FlowValueStates& before,
                           const BindingPathIndex& paths) {
  if (before.topology == flow.TopologyStamp()) return before.complete_paths;
  // A fresh projection can only withdraw edges. Previously masked edges
  // could instead reopen, so require an independent forest in that case.
  if (before.topology.retired) return false;
  const auto reached = before.Reachable();
  for (const auto& edge : flow.edges) {
    if (edge.active == static_cast<bool>(reached[edge.from.value])) continue;
    if (edge.active) return false;
    // A removed input cannot affect a surviving join. An isolated target
    // must already have been an identity. A newly sole edge could change
    // every downstream shortcut, so reject the whole handoff.
    const auto head = flow.events[edge.to.value].incoming;
    if (head ? !flow.edges[*head].incoming : paths.states[edge.to.value].root != edge.to)
      return false;
  }
  return true;
}
}  // namespace

std::variant<RecoveryProjection, UnpairedExceptionStages, TreeStructureError> TryPrepareRecoveryProjection(
    const FunctionTree& tree,LegacyFlowProjection projection,const RecoveryExpressionInput& supplied,
    FlowKindScratch* workspace, const DeclarationExpressionSource* declaration) {
  try {
    // Only this bootstrap may attach a completed domain product. Accepting an
    // external span here would let a trial borrow another plan's type proof.
    const MethodPerformanceScope performance(MethodPhase::kRecoveryProjection, true);
    RequireTree(supplied.normal_kinds.empty(),TreeStructureError::kOwnership);
    if (declaration) {
      const auto same = [](auto a, auto b) { return a.data() == b.data() && a.size() == b.size(); };
      const BindingPlanView base{declaration->plan};
      const auto& view = supplied.bindings;
      RequireTree(&tree == &declaration->tree && same(declaration->equations, supplied.equations) &&
          same(declaration->postorder, supplied.postorder) &&
          same(base.primitives, view.primitives) && same(base.literals, view.literals) &&
          same(base.read_literals, view.read_literals) && same(base.read_bindings, view.read_bindings) &&
          same(base.read_sources, view.read_sources) && same(base.aliases, view.aliases) &&
          same(base.storage, view.storage) && same(base.replacements, view.replacements) &&
          same(base.transports, view.transports), TreeStructureError::kOwnership);
    }
    RecoveryProjection result;auto input=supplied;
    if (input.method)
      RequireTree(input.method->Matches(tree, input) && projection.checked_inputs == &input.method->inputs,
                  TreeStructureError::kOwnership);
    const CanonicalBindingProjection normalized(tree.symbols.size(), input.bindings.aliases,
        input.bindings.storage);
    input.bindings.aliases = normalized.Aliases();
    input.bindings.storage = normalized.Storage();
    // These passes refine initialization and domains of one unchanged
    // expression plan. Its replacement/transport edges do not change.
    RequireTree(input.bindings.replacements.size() == tree.expressions.size() &&
        input.bindings.transports.size() == tree.expressions.size(), TreeStructureError::kOwnership);
    if (input.original) CheckOriginalFlow(tree, *input.original);
    // Initial facts, joint propagation and refinement see the same normalized
    // proposal. No equation or inferred domain is shared across revisions.
    std::optional<FlowKindScratch> local;
    ProjectionEquations resolved(tree, input, workspace ? *workspace : local.emplace());
    const auto order = resolved.Order();
    {
      if (workspace) workspace->Supply(result);
      AnalyzeOrderedRecoveryExpressions(tree, result.expressions, result.flow.normal_kinds,
          input, order, {}, {}, resolved.Rows(), declaration ? &declaration->structure : nullptr, input.method);
      Apply(projection, input, result);
      projection.canonical_bindings = &normalized;
      projection.canonical_order = input.canonical_order && input.canonical_order->MatchesTree(tree) ? input.canonical_order : nullptr;
    }
    auto& traversal = input.method ? input.method->candidate.traversal : resolved.scratch.traversal;
    FlowTraversal::Replay replay(traversal, result.flow);
    auto initialization_program = analysis::MethodAnalysisContext::Recovery::BuildCandidate(
        tree, projection, input.method, result.flow, result.placement_,
        workspace, replay);
    result.entry_ = result.flow.entry;
    result.topology_ = result.flow.TopologyStamp();
    FlowNormalKinds domains;
    FlowValueStates value_states;
    SolvedEventProofs proofs;
    // Every projection solves initialization and source values against the
    // same executable completions. Original evidence refines proven raw
    // identities when present; its absence does not select another solver.
    {
      auto& reachability = initialization_program.reachability;
      // The solver consumes these clauses, retaining guard IDs in the
      // traversal index. Physical edge IDs must remain stable until it ends.
      {
        // The joint solver owns the changing assignment table. It seeds
        // effects and store retention together from these definitions.
        const FlowEffectInput completion{result.expressions.evaluations,
            result.expressions.normal_stores, {}, {}, {}, input.method ? &input.method->intrinsics : nullptr};
        RecoveryFlow::BindingTransfers transfers(result.flow, resolved.scratch.binding_units);
        auto analyzed = BuildFlowValueStates(result.flow,
            reachability.Available() ? &reachability : nullptr,&tree,&completion,&result.binding_actions,&result.paths_,
            input.method != nullptr, workspace ? &workspace->binding_storage : nullptr,
            workspace ? &workspace->binding_buffers : nullptr, &transfers, FlowReadLayout::kEmittedReferences);
        if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
        value_states=std::get<FlowValueStates>(std::move(analyzed));
        auto typed=SolveProjectionDomains(tree,result.flow,value_states,completion,initialization_program,resolved,transfers,proofs,
            input.method ? ResultCoverage::kMethodIndex : ResultCoverage::kIndependent, &replay);
        if(const auto* error=std::get_if<TreeStructureError>(&typed))throw *error;
        domains=std::get<FlowNormalKinds>(std::move(typed));
        value_states.completion = nullptr;
        if (result.binding_actions && value_states.forwarding)
          result.paths_ = std::move(value_states.forwarding);
        else if (result.paths_)
          value_states.complete_paths = true;  // ReleaseComplete on the unprojected path.
        if (workspace) {
          workspace->RetirePaths(value_states.forwarding);
          value_states.Clear();
          workspace->binding_storage = std::move(static_cast<FlowValueStorage&>(value_states));
        }
      }
    }
    if (workspace) {
      auto& buffers = workspace->binding_buffers.initialization;
      initialization_program.clauses.clear();
      initialization_program.observations.clear();
      if (initialization_program.clauses.capacity() > buffers.clauses.capacity())
        buffers.clauses.swap(initialization_program.clauses);
      if (initialization_program.observations.capacity() > buffers.observations.capacity())
        buffers.observations.swap(initialization_program.observations);
    }
    initialization_program = {};
    {
      RequireTree(domains.initialized_reads.size()==tree.expressions.size(),TreeStructureError::kOwnership);
      RequireTree(domains.captured_inputs.empty(),TreeStructureError::kOwnership);
    }
    auto refined_input=input;refined_input.normal_kinds=domains.expressions;
    // The joint solve can exclude a throw without discharging the physical
    // occurrence consumed by an original handler/close correspondence.
    RefineRecoveryExpressions(tree,refined_input,order,domains.initialized_reads,
        result.flow.original_evaluation_demand,result.expressions,resolved.Rows(),result.flow,domains,proofs);
    result.initialized_reads = std::move(domains.initialized_reads);
    auto refined=RefineRecoveryFlowEffects(result.flow,tree,result.expressions.evaluations,
        result.expressions.normal_stores, domains.executable, input.method ? &input.method->intrinsics : nullptr,
        resolved.scratch.stores, &proofs, result.placement_ ? &result.placement_->order : nullptr);
    if(const auto* error=std::get_if<TreeStructureError>(&refined))throw *error;
    if (workspace) {
      // Refine consumed both spans synchronously. Published domains and
      // reachability live in the projection and never alias these buffers.
      refined_input.normal_kinds = {};
      workspace->work_values = std::move(domains.expressions);
      workspace->work_edges = std::move(domains.executable);
    }
    // Certify structural shortcuts only. Solved reachability still needs
    // the independent activation check below before it can be published.
    if (result.paths_) {
      if (PreservesBindingPaths(result.flow, value_states, *result.paths_))
        result.topology_ = result.flow.TopologyStamp();
      else if (workspace) workspace->RetirePaths(result.paths_);
      else result.paths_.reset();
    }
    if (workspace) value_states.RetirePoints(workspace->binding_buffers.initialization.points);
    if (result.placement_ && !result.placement_->order.Matches(result.flow))
      result.placement_.reset();
    // Only the joint solve can retire TDZ/conversion exits. Correspondence was
    // checked before it ran; execution count consumes these same-revision
    // solved completions, never raw opcode effects or caller-supplied masks.
    VerifyNumericUpdateRecovery(tree,result.flow);
    const bool stages_match = ExceptionStageCountsMatch(result.flow);
    result.flow.normal_truths=std::move(domains.truths);
    // Within this solve refinement only selects a subset of activated edges.
    // Equal cardinality therefore proves that no additional exit was removed.
    if (result.flow.ActiveEdgeCount() == domains.activated_edges &&
        domains.reached.size() == result.flow.events.size()) {
      result.entry_ = result.flow.entry;
      result.topology_ = result.flow.TopologyStamp();
      result.reached_ = std::move(domains.reached);
    } else if (workspace) {
      domains.reached.clear();
      workspace->work_reached = std::move(domains.reached);
    }
    if (!stages_match) {
      const UnpairedExceptionStages rejected{result.flow.events.size(), result.flow.ActiveEdgeCount()};
      if (workspace) workspace->Retire(result);
      return rejected;
    }
    return result;
  } catch (const UnpairedExceptionStages& conflict) {
    return conflict;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
std::variant<RecoveryProjection,TreeStructureError> PrepareRecoveryProjection(
    const FunctionTree& tree, LegacyFlowProjection projection, const RecoveryExpressionInput& input) {
  auto prepared = TryPrepareRecoveryProjection(tree, projection, input, nullptr);
  if (const auto* error = std::get_if<TreeStructureError>(&prepared)) return *error;
  if (std::holds_alternative<UnpairedExceptionStages>(prepared)) return TreeStructureError::kOwnership;
  return std::get<RecoveryProjection>(std::move(prepared));
}
}  // namespace abcd::source
