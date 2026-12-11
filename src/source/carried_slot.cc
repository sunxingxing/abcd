// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "carried_slot.h"
#include "carried_declarations.h"

namespace abcd::source {
namespace {
template <class T>
const T* Node(const FunctionTree& tree, ExprId expression, TreeOriginId origin) {
  if (expression.value >= tree.expressions.size() || origin.value >= tree.origins.size()) return nullptr;
  const auto& node = tree.expressions[expression.value];
  return node.origin == origin ? std::get_if<T>(&node.expression) : nullptr;
}

bool Undefined(const FunctionTree& tree, ExprId expression, TreeOriginId origin) {
  const auto* literal = Node<TreeLiteral>(tree, expression, origin);
  return literal && std::holds_alternative<UndefinedLiteral>(*literal);
}

bool StateBinding(const FunctionTree& tree, SymbolId state) {
  if (state.value >= tree.symbols.size()) return false;
  const auto& symbol = tree.symbols[state.value];
  return symbol.declaration == DeclarationKind::kLet &&
      (symbol.kind == BindingKind::kLocal || symbol.kind == BindingKind::kCapture ||
       IsCarriedPending(tree, state));
}

bool ValueKey(const FunctionTree& tree, NameId key) {
  return tree.identity.contract == SourceContract::kLanguageSourceV10 &&
      key.value < tree.names.size() && tree.names[key.value] == u"0";
}

const MemberExpr* ValueMember(const FunctionTree& tree, NameId key, ExprId expression, TreeOriginId origin) {
  if (!ValueKey(tree, key)) return nullptr;
  const auto* member = Node<MemberExpr>(tree, expression, origin);
  return member && member->lookup == analysis::PropertyLookup::kObject && member->key == MemberKey{key}
      ? member : nullptr;
}
}  // namespace

bool VerifyCarriedSlotStateValue(
    const FunctionTree& tree, SymbolId state, ExprId expression, TreeOriginId origin) {
  if (tree.identity.contract != SourceContract::kLanguageSourceV10 || !StateBinding(tree, state)) return false;
  const auto* symbol = Node<SymbolExpr>(tree, expression, origin);
  return symbol && symbol->symbol == state &&
      symbol->loading == analysis::ModuleLoading::kOrdinary && symbol->domain == analysis::ModuleDomain::kOrdinary;
}

std::optional<ExprId> VerifyCarriedSlotHoleTest(
    const FunctionTree& tree, SymbolId state, ExprId expression, TreeOriginId origin) {
  const auto* test = Node<BinaryExpr>(tree, expression, origin);
  if (!test || test->operation != analysis::BinaryOperator::kStrictEqual ||
      !VerifyCarriedSlotStateValue(tree, state, test->left, origin) || !Undefined(tree, test->right, origin)) return {};
  return test->left;
}

std::optional<CarriedSlotRead> VerifyCarriedSlotRead(
    const FunctionTree& tree, CarriedSlotBinding binding, ExprId expression, TreeOriginId origin) {
  const auto* member = ValueMember(tree, binding.value_key, expression, origin);
  if (!member || !VerifyCarriedSlotStateValue(tree, binding.state, member->base, origin)) return {};
  return CarriedSlotRead{member->base, expression};
}

bool VerifyCarriedSlotWrap(
    const FunctionTree& tree, NameId key, ExprId expression, ExprId value, TreeOriginId origin) {
  if (!ValueKey(tree, key) || value.value >= tree.expressions.size()) return false;
  const auto* wrapper = Node<ObjectExpr>(tree, expression, origin);
  if (!wrapper || wrapper->kind != AggregateKind::kArray || wrapper->buffered ||
      wrapper->properties.count != 1 || wrapper->properties.first >= tree.properties.size()) return false;
  const auto& field = tree.properties[wrapper->properties.first];
  return field.key == key && field.value == value && field.origin == origin &&
      field.name_setting == analysis::PropertyNameSetting::kNone &&
      field.effect == ObjectPropertyEffect::kDefine && !field.computed_key &&
      field.kind == ObjectPropertyKind::kData;
}

std::optional<CarriedSlotStore> VerifyCarriedSlotStore(
    const FunctionTree& tree, CarriedSlotBinding binding, ExprId expression, ExprId value,
    TreeOriginId origin, CarriedStoreResult result) {
  if (!StateBinding(tree, binding.state)) return {};
  auto commit = expression;
  std::optional<ExprId> observed;
  switch (result) {
    case CarriedStoreResult::kValue: {
      const auto* member = ValueMember(tree, binding.value_key, expression, origin);
      if (!member) return {};
      commit = member->base;
      observed = expression;
      break;
    }
    case CarriedStoreResult::kDiscarded: break;
    default: return {};
  }
  const auto* write = Node<AssignmentExpr>(tree, commit, origin);
  const auto* slot = write ? std::get_if<SymbolTarget>(&write->target) : nullptr;
  if (!slot || slot->symbol != binding.state || write->lookup != analysis::PropertyLookup::kObject ||
      !VerifyCarriedSlotWrap(tree, binding.value_key, write->value, value, origin)) return {};
  return CarriedSlotStore{write->value, commit, observed};
}

std::optional<CarriedStoreOccurrence> InspectCarriedSlotStore(
    const FunctionTree& tree, SymbolId state, ExprId expression, TreeOriginId origin,
    CarriedStoreResult result, std::optional<NameId> key) {
  auto write = expression;
  if (result == CarriedStoreResult::kValue) {
    const auto* member = Node<MemberExpr>(tree, expression, origin);
    if (!member) return {};
    write = member->base;
  }
  const auto* assignment = Node<AssignmentExpr>(tree, write, origin);
  const auto* wrapper = assignment ? Node<ObjectExpr>(tree, assignment->value, origin) : nullptr;
  if (!wrapper || wrapper->properties.count != 1 || wrapper->properties.first >= tree.properties.size()) return {};
  const auto property = PropertyId{wrapper->properties.first};
  const auto& value = tree.properties[property.value];
  if (!value.key || (key && key != value.key)) return {};
  const auto syntax = VerifyCarriedSlotStore(tree, {state, *value.key}, expression, value.value, origin, result);
  if (!syntax) return {};
  return CarriedStoreOccurrence{*syntax, property};
}

std::optional<CarriedSlotGuardedRead> VerifyCarriedSlotGuardedRead(
    const analysis::ValueProgram& graph, analysis::OpId guard, const ExpressionConstants& constants,
    const FunctionTree& tree, CarriedSlotBinding binding, ExprId expression,
    TreeOriginId read_origin, TreeOriginId expression_origin) {
  const auto* branches = Node<ConditionalExpr>(tree, expression, expression_origin);
  if (!branches || VerifyNamedTdzGuard(graph, guard, constants, tree, expression,
      {branches->condition, branches->alternate})) return {};
  const auto test = VerifyCarriedSlotHoleTest(tree, binding.state, branches->condition, read_origin);
  const auto read = VerifyCarriedSlotRead(tree, binding, branches->alternate, read_origin);
  if (!test || !read) return {};
  return CarriedSlotGuardedRead{*test, branches->consequent, *read};
}
}  // namespace abcd::source
