// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CALL_PLAN_H_
#define ABCD_SOURCE_CALL_PLAN_H_

#include "evaluation_plan.h"
#include "abcd/source/call_reference.h"

namespace abcd::source {
// Native value syntax supplies undefined. Omission requires an exact constant
// and an operand with no independent source evaluation to preserve.
[[nodiscard]] bool HasUndefinedApplyReceiver(const analysis::ValueProgram&,
    const EvaluationPlan&, const analysis::ValueOp&);
// Native binding obligation shared by scheduling and fresh call verification.
// Protocol-owned calls and undefined-receiver apply remain NoCall/value calls;
// property identity, receiver stability and total order still need their proofs.
[[nodiscard]] bool NeedsMemberReference(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId call);
[[nodiscard]] std::optional<analysis::OpId> MemberProperty(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId);
// Direct origin in the verified value graph, before evaluation placement.
[[nodiscard]] std::optional<analysis::OpId> MemberProperty(
    const analysis::ValueProgram&, analysis::OpId);
[[nodiscard]] bool MemberReferenceInline(const analysis::ValueProgram&, const EvaluationPlan&,
    analysis::OpId call, analysis::OpId property);
// Whether a phased schedule already supplies the original Reference's
// native occurrence. Receiver identity remains a call-verification check.
[[nodiscard]] bool PhasedMemberReferencePlaced(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId call, analysis::OpId property);
// Both operands are resolved at the property occurrence. Retained copies
// require the independent SSA identity proof.
[[nodiscard]] bool InlineReceiverIdentity(const analysis::ValueProgram&, const EvaluationPlan&,
    const analysis::ValueOperand& base, const analysis::ValueOperand& receiver);
struct NoCall {};
enum class EvalMode : std::uint8_t { kIndirect };
struct ValueCall { EvalMode eval = EvalMode::kIndirect; std::optional<analysis::OpId> array; };
// guarded: the callee read is a predicate snapshot whose only other uses are
// null/undefined comparisons (`o.m?.(...)`). Only the native optional-call
// projection may print it; the snapshot binding is then never materialized.
struct MemberCall { analysis::OpId property; analysis::UseId receiver; std::optional<analysis::OpId> array; bool guarded = false; };
// Absent is the ordinary explicit argument range. Present identifies the exact
// private array consumed by NEWOBJAPPLY; shared arrays are never expanded.
struct ConstructCall {
  std::optional<analysis::OpId> array;
  std::optional<analysis::OpId> constructor;
  ArrayArgumentForm form = ArrayArgumentForm::kExpand;
  bool operator==(const ConstructCall&) const = default;
};
// The VM supplies the callee, receiver, and register arguments as separate
// inputs. The destination must certify a host primitive before requesting this.
struct HostedReceiverCall {};
// Raw operands stay materialized until source syntax proves a grouped native
// optional Reference. This alternative has no host binding.
struct JoinedReceiverCall { analysis::OpId property; };
using CallBinding = std::variant<NoCall, ValueCall, MemberCall, ConstructCall, HostedReceiverCall, JoinedReceiverCall>;
struct CallPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<CallBinding> operations;
};
enum class CallPlanError : std::uint8_t {
  kRevision, kEvaluation, kCallee, kReceiver, kReference, kBinding,
  kResourceLimit, kWorkLimit, kArrayArguments, kConstructorIdentity
};
struct CallPlanFailure {
  CallPlanError kind;
  std::variant<std::monostate, CallReferenceError, CallSpreadError> cause;
  std::optional<abc::CodeOffset> pc, working_pc;
  std::optional<CallReferenceEvidence> reference;
  CallPlanFailure(CallPlanError value) : kind(value) {}  // NOLINT: implicit error kind.
  bool operator==(CallPlanError value) const { return kind == value; }
};
// Scoped to one verified, immutable graph/evaluation pair. Count canonical
// observations only on the first apply. No operation pre-scan or plan cache.
class CallArgumentUses {
 public:
  CallArgumentUses(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation)
      : graph_(graph), evaluation_(evaluation) {}
  [[nodiscard]] bool SoleUse(analysis::ValueId value);

 private:
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& evaluation_;
  std::vector<std::uint8_t> counts_;
};
// A CommonJS retry can project explicit receivers through Reflect.apply.
// That capability says nothing about constructor dispatch. All other
// host operations still require their own destination proof.
[[nodiscard]] inline bool CommonJsConstructHosts(HostOperationSet host) {
  host.Remove(HostOperation::kCallReceiver);
  return host.Empty();
}
// Requires the common private array and evaluation proofs. The pinned dynamic
// frontend re-creates the private array and emits NEWOBJAPPLY only if the
// argument list itself contains a spread. A saved array would need a new
// iterator evaluation, even when its initializer originally had a spread.
[[nodiscard]] bool CanRecompileConstructSpread(
    const EvaluationPlan&, const analysis::ValueOp&, analysis::OpId array);
// Normal, verified IR only. Member syntax consumes an inlined property read
// with exactly the same stable receiver value. No .call lookup or staged IIFE.
// Value calls must print indirect-call syntax even if their identifier is eval.
[[nodiscard]] std::variant<CallPlan, CallPlanFailure> BuildCallPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, const ForOfEvaluationInput* iteration = nullptr,
    HostOperationSet host = {}, FamilySourceDestination destination = FamilySourceDestination::kUnspecified);
// Checks supplied binding records, not a regenerated plan. Does not replace
// final AST operand/receiver and generated-order correspondence checks.
[[nodiscard]] std::variant<std::uint64_t, CallPlanFailure> VerifyCallPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const CallPlan& plan, const ForOfEvaluationInput* iteration = nullptr,
    HostOperationSet host = {}, FamilySourceDestination destination = FamilySourceDestination::kUnspecified);
// Same call/reference checks with verified phased evaluation. In particular,
// an explicit receiver does not permit a .call lookup or getter re-evaluation.
[[nodiscard]] std::variant<CallPlan, CallPlanFailure> BuildPhasedCallPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, const ForOfEvaluationInput* iteration = nullptr,
    HostOperationSet host = {}, FamilySourceDestination destination = FamilySourceDestination::kUnspecified);
[[nodiscard]] std::variant<std::uint64_t, CallPlanFailure> VerifyPhasedCallPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const CallPlan& plan, const ForOfEvaluationInput* iteration = nullptr,
    HostOperationSet host = {}, FamilySourceDestination destination = FamilySourceDestination::kUnspecified);
}  // namespace abcd::source
#endif
