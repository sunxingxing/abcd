// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CARRIED_SLOT_H_
#define ABCD_SOURCE_CARRIED_SLOT_H_

#include "expression_observation.h"
#include "named_tdz.h"

namespace abcd::source {

// The owner supplies an initialized source let/capture for each dynamic
// activation. Only that owner may prove non-escape and the legal copy/restore
// frontier. A snapshot copies the binding value, so replacing the old
// binding later cannot modify an already saved wrapper.
struct CarriedSlotBinding {
  SymbolId state;
  NameId value_key;
};
enum class CarriedStoreResult : std::uint8_t { kDiscarded, kValue };

// Emit and add_property use the enclosing AST arena and its existing grant.
// Bind the key to "0" and select this only for a verified JS destination.
// Undefined encodes Hole in storage alone; [void 0] is initialized.
template <class Emit>
ExprId EmitCarriedSlotHoleTest(SymbolId state, TreeOriginId origin, Emit&& emit) {
  const auto read = emit(SymbolExpr{state}, origin);
  const auto hole = emit(TreeLiteral{UndefinedLiteral{}}, origin);
  return emit(BinaryExpr{analysis::BinaryOperator::kStrictEqual, read, hole}, origin);
}

template <class Emit>
ExprId EmitCarriedSlotRead(CarriedSlotBinding binding, TreeOriginId origin, Emit&& emit) {
  const auto state = emit(SymbolExpr{binding.state}, origin);
  return emit(MemberExpr{state, binding.value_key}, origin);
}

template <class Emit, class AddProperty>
ExprId EmitCarriedSlotWrap(NameId value_key, ExprId value, TreeOriginId origin,
                         Emit&& emit, AddProperty&& add_property) {
  // A plain array element has no property NamedEvaluation. A direct
  // anonymous RHS retains its original name, and no iterator is consumed.
  const auto property = add_property(DataProperty{value_key, value, origin});
  return emit(ObjectExpr{{property.value, 1}, AggregateKind::kArray}, origin);
}

template <class Emit, class AddProperty>
ExprId EmitCarriedSlotStore(CarriedSlotBinding binding, ExprId value, TreeOriginId origin,
                          CarriedStoreResult result, Emit&& emit, AddProperty&& add_property) {
  const auto wrapped = EmitCarriedSlotWrap(binding.value_key, value, origin, emit, add_property);
  const auto write = emit(AssignmentExpr{SymbolTarget{binding.state}, wrapped}, origin);
  // The assignment's value is the particular wrapper just committed. Its own
  // field gives the original RHS without repeating an activation-slot read.
  return result == CarriedStoreResult::kValue
      ? emit(MemberExpr{write, binding.value_key}, origin) : write;
}

template <class Emit>
ExprId EmitCarriedSlotGuardedRead(CarriedSlotBinding binding, TreeOriginId read_origin,
                                TextId guard_name, TreeOriginId guard_origin,
                                TreeOriginId expression_origin, Emit&& emit) {
  const auto test = EmitCarriedSlotHoleTest(binding.state, read_origin, emit);
  const auto fail = emit(NamedTdzExpr{guard_name}, guard_origin);
  const auto value = EmitCarriedSlotRead(binding, read_origin, emit);
  return emit(ConditionalExpr{test, fail, value}, expression_origin);
}

// Effects belong to these particular verified intrinsic actions. Children
// still evaluate in source order, reentrant RHS calls see the old state, and
// only normal RHS completion reaches the write. No range of ordinary member
// operations can consume the private own-data premise.
enum class CarriedSlotAction : std::uint8_t { kReadBinding, kReadPayload, kAllocateWrapper, kWriteBinding };
[[nodiscard]] inline SourceEffects CarriedSlotEffects(CarriedSlotAction action) {
  using Effect = analysis::LanguageEffect;
  switch (action) {
    case CarriedSlotAction::kReadBinding: return {Effect::kEnvironmentRead | Effect::kLexicalRead};
    case CarriedSlotAction::kReadPayload: return {};
    case CarriedSlotAction::kAllocateWrapper: return {Effect::kAllocation};
    case CarriedSlotAction::kWriteBinding: return {Effect::kEnvironmentRead | Effect::kLexicalWrite};
  }
  std::terminate();
}

struct CarriedSlotRead {
  ExprId state;
  ExprId value;
};
struct CarriedSlotGuardedRead {
  ExprId test_state;
  ExprId throw_expression;
  CarriedSlotRead read;
};
struct CarriedSlotStore {
  ExprId wrapper;
  ExprId write;
  std::optional<ExprId> projected_result;
};
struct CarriedStoreOccurrence {
  CarriedSlotStore syntax;
  PropertyId property;
};

// Match the exact lexical binding, intrinsic shape and original provenance.
// These are occurrence certificates, not lifetime, escape, or scope proofs.
// Require the independently checked raw operand/cell and the exact AST shape
// to stay coupled through downstream recovery and publication.
[[nodiscard]] bool VerifyCarriedSlotStateValue(
    const FunctionTree&, SymbolId state, ExprId expression, TreeOriginId origin);
[[nodiscard]] std::optional<ExprId> VerifyCarriedSlotHoleTest(
    const FunctionTree&, SymbolId state, ExprId expression, TreeOriginId origin);
[[nodiscard]] std::optional<CarriedSlotRead> VerifyCarriedSlotRead(
    const FunctionTree&, CarriedSlotBinding, ExprId expression, TreeOriginId origin);
[[nodiscard]] bool VerifyCarriedSlotWrap(
    const FunctionTree&, NameId value_key, ExprId expression, ExprId value, TreeOriginId origin);
[[nodiscard]] std::optional<CarriedSlotStore> VerifyCarriedSlotStore(
    const FunctionTree&, CarriedSlotBinding, ExprId expression, ExprId value,
    TreeOriginId origin, CarriedStoreResult);
// Match a wrapper before checking the RHS's original operand. The property
// census consumes only the property of this exact verified write.
[[nodiscard]] std::optional<CarriedStoreOccurrence> InspectCarriedSlotStore(
    const FunctionTree&, SymbolId state, ExprId expression, TreeOriginId origin,
    CarriedStoreResult, std::optional<NameId> key = {});
[[nodiscard]] std::optional<CarriedSlotGuardedRead> VerifyCarriedSlotGuardedRead(
    const analysis::ValueProgram&, analysis::OpId guard, const ExpressionConstants&,
    const FunctionTree&, CarriedSlotBinding, ExprId expression,
    TreeOriginId read_origin, TreeOriginId expression_origin);

}  // namespace abcd::source
#endif
