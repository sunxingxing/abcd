// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "integer_nan.h"
#include "../analysis/register_value_rule.h"
#include "../analysis/value_edits.h"
#include <new>
#include <stdexcept>
namespace abcd::source {
bool IntegerCoercion(const analysis::ValueOperation& operation) {
  if (const auto* unary = std::get_if<analysis::ValueUnary>(&operation)) return unary->op == analysis::UnaryOperator::kBitNot;
  const auto* binary = std::get_if<analysis::ValueBinary>(&operation);
  if (!binary) return false;
  using B = analysis::BinaryOperator;
  switch (binary->op) {
    case B::kBitAnd: case B::kBitOr: case B::kBitXor:
    case B::kShiftLeft: case B::kShiftRightSigned: case B::kShiftRightUnsigned: return true;
    case B::kAdd: case B::kSubtract: case B::kMultiply: case B::kDivide:
    case B::kRemainder: case B::kExponent: case B::kEqual: case B::kNotEqual:
    case B::kLess: case B::kLessEqual: case B::kGreater: case B::kGreaterEqual:
    case B::kStrictEqual: case B::kStrictNotEqual: case B::kIn: case B::kInstanceOf: return false;
  }
  return false;
}
bool ErasableNaN(const analysis::ValueOperand& operand) {
  const auto* number = std::get_if<analysis::Float64Bits>(&operand);
  if (!number || number->value == CanonicalNaNBits()) return false;
  const auto kinds = analysis::detail::FloatNumberKinds(*number);
  return kinds.IsNumber() && !kinds.IsNonNaNNumber();
}
namespace {
using Error = EvaluationError;
constexpr std::uint8_t kIntegerObservation = 1, kOtherObservation = 2;
void Require(bool valid) { if (!valid) throw Error::kOwnership; }
bool CopyIdentity(const analysis::ValueProgram& graph, const analysis::ValueOp& op) {
  return op.life == analysis::ValueLife::kLive && op.result && op.use_count == 1 &&
      std::holds_alternative<analysis::ValueCopy>(op.operation) && analysis::CanErasePureOp(op) &&
      op.first_use.value < graph.uses.size() &&
      std::holds_alternative<analysis::ValueId>(graph.uses[op.first_use.value].operand);
}
// Alias identities are already checked. One census of real observations, not
// a per-constant traversal: only integer coercion may discard a NaN payload.
std::vector<std::uint8_t> Observations(const analysis::ValueProgram& graph, const EvaluationPlan& plan) {
  std::vector<std::uint8_t> observed; observed.resize(graph.values.size());
  std::vector<analysis::ValueId> roots, pending;
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  std::vector<Visit> visits;
  roots.resize(graph.values.size()); pending.resize(graph.values.size()); visits.resize(graph.values.size());
  for (std::size_t i=0;i<roots.size();++i) { roots[i] = {static_cast<std::uint32_t>(i)}; }
  for (const auto& op : graph.ops) {
    if (!CopyIdentity(graph,op)) continue;
    const auto source = std::get<analysis::ValueId>(graph.uses[op.first_use.value].operand);
    Require(op.result->value < roots.size() && source.value < roots.size()); roots[op.result->value] = source;
  }
  // Exact copies preserve payload even when materialized in the normal route.
  // Compress the functional graph once; never walk a chain for every use.
  for (std::size_t i=0;i<roots.size();++i) {
    if (visits[i] == Visit::kDone) continue;
    std::size_t count=0; analysis::ValueId cursor{static_cast<std::uint32_t>(i)};
    while (visits[cursor.value] == Visit::kUnseen && roots[cursor.value] != cursor) {
      visits[cursor.value]=Visit::kActive; pending[count++]=cursor; cursor=roots[cursor.value];
    }
    Require(visits[cursor.value] != Visit::kActive);
    const auto root=roots[cursor.value]; visits[cursor.value]=Visit::kDone;
    for (std::size_t j=0;j<count;++j) { roots[pending[j].value]=root; visits[pending[j].value]=Visit::kDone; }
  }
  for (const auto& use : graph.uses) {
    if (use.life != analysis::ValueLife::kLive) continue;
    const auto* value = std::get_if<analysis::ValueId>(&use.operand); if (!value) continue;
    Require(value->value < graph.values.size());
    const auto root = roots[value->value]; Require(root.value < observed.size());
    const auto* owner = std::get_if<analysis::OpId>(&use.owner);
    bool integer = false;
    if (owner) {
      Require(owner->value < graph.ops.size() && owner->value < plan.operations.size());
      const auto& op = graph.ops[owner->value];
      if (op.life != analysis::ValueLife::kLive || CopyIdentity(graph,op) || plan.operations[owner->value].kind == EvaluationKind::kElidedPure ||
          plan.operations[owner->value].kind == EvaluationKind::kAlias) continue;
      integer = use.purpose == analysis::ReadPurpose::kOperand && IntegerCoercion(op.operation);
    }
    observed[root.value] |= integer ? kIntegerObservation : kOtherObservation;
  }
  return observed;
}
bool Candidate(const analysis::ValueProgram& graph, const EvaluationPlan& plan, std::size_t i) {
  const auto& op = graph.ops[i];
  return op.life == analysis::ValueLife::kLive && op.result && op.result->value < graph.values.size() &&
      plan.operations[i].kind != EvaluationKind::kElidedPure && plan.operations[i].kind != EvaluationKind::kAlias &&
      std::holds_alternative<analysis::ValueCopy>(op.operation) && analysis::CanErasePureOp(op) && op.use_count == 1 &&
      op.first_use.value < graph.uses.size() && ErasableNaN(graph.uses[op.first_use.value].operand);
}
}
std::variant<IntegerNaNCost, EvaluationFailure> BuildIntegerNaNs(const analysis::ValueProgram& graph,
    EvaluationPlan& plan) {
  try {
    Require(plan.operations.size() == graph.ops.size() && plan.integer_nans.empty());
    bool any = false;
    for (std::size_t i=0;i<graph.ops.size();++i) { any |= Candidate(graph,plan,i); }
    if (!any) return IntegerNaNCost{};
    plan.integer_nans.resize(graph.ops.size());
    const auto observations = Observations(graph,plan);
    for (std::size_t i=0;i<graph.ops.size();++i) {
      if (Candidate(graph,plan,i) && observations[graph.ops[i].result->value] == kIntegerObservation)
        plan.integer_nans[i] = NaNProjection::kIntegerCoercion;
    }
    return IntegerNaNCost{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, EvaluationFailure> VerifyIntegerNaNs(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan) {
  try {
    if (plan.integer_nans.empty()) return std::uint64_t{0};
    Require(plan.integer_nans.size() == graph.ops.size());
    const auto observations = Observations(graph,plan);
    for (std::size_t i=0;i<graph.ops.size();++i) {
      if (plan.integer_nans[i] == NaNProjection::kExact) continue;
      Require(plan.integer_nans[i] == NaNProjection::kIntegerCoercion && Candidate(graph,plan,i) &&
          observations[graph.ops[i].result->value] == kIntegerObservation);
    }
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}
