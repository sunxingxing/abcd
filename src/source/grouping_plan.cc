// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "grouping_plan.h"
#include "expression_children.h"
#include <limits>

namespace abcd::source {
namespace {
std::vector<ExpressionSyntaxFacts> Facts(const FunctionTree& tree) {
  struct Visit { ExprId id; bool finish; };
  std::vector<ExpressionSyntaxFacts> result;
  std::vector<std::uint8_t> state;
  std::vector<Visit> stack;
  result.resize(tree.expressions.size());
  state.resize(tree.expressions.size());
  if (tree.expressions.size() > std::numeric_limits<std::size_t>::max() / 2)
    throw TreeStructureError::kResourceLimit;
  stack.resize(tree.expressions.size() * 2);
  // Postorder over the checked forest; no dependence on arena allocation order
  // and no repeated scans of a left spine. Every buffer is prepaid.
  for (std::size_t root = 0; root < tree.expressions.size(); ++root) {
    if (state[root] == 2) continue;
    std::size_t depth = 1;
    stack[0] = {ExprId{static_cast<std::uint32_t>(root)}, false};
    while (depth) {
      const auto visit = stack[--depth]; const auto id = visit.id.value;
      RequireTree(id < result.size(), TreeStructureError::kOwnership);
      const auto& node = tree.expressions[id].expression;
      if (!visit.finish) {
        if (state[id] == 2) continue;
        RequireTree(state[id] == 0, TreeStructureError::kOwnership);
        state[id] = 1;
        RequireTree(depth < stack.size(), TreeStructureError::kOwnership);
        stack[depth++] = {visit.id, true};
        VisitExpressionChildren(tree, node, [&](ExprId child) {
          RequireTree(depth < stack.size(), TreeStructureError::kOwnership);
          stack[depth++] = {child, false};
        });
        continue;
      }
      auto& fact = result[id]; const auto* object = std::get_if<ObjectExpr>(&node);
      fact.object_literal = std::holds_alternative<EmptyObjectExpr>(node) ||
          (object && object->kind == AggregateKind::kObject);
      fact.statement_hazard = fact.object_literal || std::holds_alternative<FunctionExpr>(node) ||
          std::holds_alternative<ClassExpr>(node);
      if (const auto* literal = std::get_if<TreeLiteral>(&node))
        fact.string_literal = std::holds_alternative<TextId>(*literal);
      if (const auto* binary = std::get_if<BinaryExpr>(&node))
        fact.contains_in = binary->operation == analysis::BinaryOperator::kIn;
      VisitExpressionChildren(tree, node, [&](ExprId child) {
        fact.contains_in |= result[child.value].contains_in;
      });
      std::optional<ExprId> left;
      std::visit([&](const auto& n) {
        using T = std::decay_t<decltype(n)>;
        if constexpr (std::is_same_v<T,BinaryExpr> || std::is_same_v<T,LogicalExpr> || std::is_same_v<T,SequenceExpr>) left=n.left;
        else if constexpr (std::is_same_v<T,ConditionalExpr>) left=n.condition;
        else if constexpr (std::is_same_v<T,MemberExpr>) left=n.base;
        else if constexpr (std::is_same_v<T,MemberMutationExpr>) {
          if(std::holds_alternative<MemberCompound>(n.operation) || std::get<MemberIncrement>(n.operation).result==UpdateResult::kPostfix)left=n.target.base;
        }
        else if constexpr (std::is_same_v<T,CallExpr>) { if(n.reference!=CallReference::kValue) left=n.callee; }
        else if constexpr (std::is_same_v<T,AssignmentExpr>) {
          if(const auto* member=std::get_if<MemberTarget>(&n.target)) left=member->base;
        }
      },node);
      if (left) fact.statement_hazard |= result[left->value].statement_hazard;
      state[id] = 2;
    }
  }
  return result;
}
GroupingDecision Decide(const TreeExpression& expression, ExpressionSyntaxFacts facts, const GroupingContext& context) {
  if(context.chain_boundary) return {GroupingReason::kChainBoundary};
  if(context.directive_position && facts.string_literal) return {GroupingReason::kDirective};
  if(context.statement_start && facts.statement_hazard) return {GroupingReason::kStatementStart};
  if(!context.allow_in && facts.contains_in) return {GroupingReason::kNoIn};
  if(context.arrow_body && (facts.object_literal || std::holds_alternative<SequenceExpr>(expression)))
    return {GroupingReason::kArrowBody};
  if(std::holds_alternative<std::monostate>(context.operand.parent)) return {GroupingReason::kUnknown};
  if(const auto* grammar=std::get_if<ExpressionGrammar>(&context.operand.parent);
      grammar && *grammar==ExpressionGrammar::kUnknown) return {GroupingReason::kUnknown};
  return {ReadableOperandGrouping(expression,context.operand) ? GroupingReason::kPrecedence : GroupingReason::kNone};
}
}
std::optional<analysis::BinaryOperator> ReadableNegatedEquality(
    analysis::BinaryOperator operation, PrinterPolicy policy) {
  switch(policy) { case PrinterPolicy::kReadableV1: break; }
  using B=analysis::BinaryOperator;
  if(operation==B::kNotEqual)return B::kEqual;
  if(operation==B::kStrictNotEqual)return B::kStrictEqual;
  return {};
}
std::vector<EqualityProjection> BuildEqualityProjections(
    const FunctionTree& tree, std::span<const std::optional<ExprId>> replacements,
    PrinterPolicy policy) {
  using State = EqualityProjection;
  RequireTree(replacements.size() == tree.expressions.size(), TreeStructureError::kOwnership);
  std::vector<State> result;
  for (std::size_t root = 0; root < replacements.size(); ++root) {
    if (!replacements[root]) continue;
    if (result.empty()) result.resize(replacements.size(), State::kUnseen);
    if (result[root] != State::kUnseen) continue;
    // Reuse the immutable replacement edges as the path. Each new edge
    // is visited once for cycle detection and once to publish the proof.
    auto at = root;
    while (result[at] == State::kUnseen) {
      if (!replacements[at]) {
        const auto* binary = std::get_if<BinaryExpr>(&tree.expressions[at].expression);
        result[at] = binary && ReadableNegatedEquality(binary->operation, policy)
            ? State::kInequality : State::kOther;
        break;
      }
      result[at] = State::kVisiting;
      at = replacements[at]->value;
      RequireTree(at < result.size(), TreeStructureError::kOwnership);
    }
    const auto terminal = result[at];
    RequireTree(terminal != State::kVisiting, TreeStructureError::kOwnership);
    for (at = root; result[at] == State::kVisiting; at = replacements[at]->value)
      result[at] = terminal;
  }
  return result;
}
GroupingDecision ReadableLiteralEnvelope(const TreeLiteral& literal,const TreeOperatorContext& context) {
  if (!std::holds_alternative<UndefinedLiteral>(literal)) return {GroupingReason::kUnknown};
  const auto* grammar=std::get_if<ExpressionGrammar>(&context.parent);
  if (grammar && *grammar != ExpressionGrammar::kUnknown)
    return {GroupingReason::kNone};
  // undefined is emitted as the unary expression void 0. An exponent's
  // left operand must be an UpdateExpression or an explicit group.
  if (const auto* binary = std::get_if<analysis::BinaryOperator>(&context.parent))
    return {*binary == analysis::BinaryOperator::kExponent && context.side == OperandSide::kLeft
        ? GroupingReason::kPrecedence : GroupingReason::kNone};
  return {GroupingReason::kUnknown};
}
bool StatementIdentifierGrouping(std::u16string_view name, const GroupingContext& context) {
  const auto* parent = std::get_if<PostfixContext>(&context.operand.parent);
  return context.statement_start && parent && *parent == PostfixContext::kMemberBase && name == u"let";
}
ExpressionSyntaxFacts ExpressionHeadFacts(const TreeExpression& expression) {
  ExpressionSyntaxFacts facts;
  const auto* object = std::get_if<ObjectExpr>(&expression);
  facts.object_literal = std::holds_alternative<EmptyObjectExpr>(expression) ||
      (object && object->kind == AggregateKind::kObject);
  facts.statement_hazard = facts.object_literal || std::holds_alternative<FunctionExpr>(expression) ||
      std::holds_alternative<ClassExpr>(expression);
  if (const auto* literal = std::get_if<TreeLiteral>(&expression))
    facts.string_literal = std::holds_alternative<TextId>(*literal);
  return facts;
}
GroupingDecision ReadableGrouping(const TreeExpression& expression, const GroupingContext& context,
    ExpressionSyntaxFacts facts) { return Decide(expression, facts, context); }
GroupingPlan BuildGroupingPlan(const FunctionTree& tree, std::span<const GroupingOccurrence> uses) {
  GroupingPlan result; result.facts=Facts(tree);result.occurrences.resize(uses.size());
  for(std::size_t i=0;i<uses.size();++i) {
    const auto id=uses[i].expression.value;
    RequireTree(id<result.facts.size(),TreeStructureError::kOwnership);
    result.occurrences[i]=Decide(tree.expressions[id].expression,result.facts[id],uses[i].context);
  }
  return result;
}
bool VerifyGroupingPlan(const FunctionTree& tree,std::span<const GroupingOccurrence> uses,const GroupingPlan& plan) {
  if(plan.policy!=PrinterPolicy::kReadableV1 || plan.occurrences.size()!=uses.size()) return false;
  const auto facts=Facts(tree);
  if(facts!=plan.facts) return false;
  for(std::size_t i=0;i<uses.size();++i) {
    const auto id=uses[i].expression.value;
    if(id>=facts.size() || plan.occurrences[i]!=Decide(tree.expressions[id].expression,facts[id],uses[i].context)) return false;
  }
  return true;
}
}
