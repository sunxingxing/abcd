// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_FAILURE_INTERNAL_H_
#define ABCD_SOURCE_EVALUATION_FAILURE_INTERNAL_H_
#include "../analysis/value_operation.h"
#include "evaluation_plan.h"
namespace abcd::source {
// A name-neutral initializer is not a proof of the second, ordered name
// mutation. Named private literals have a separate proof; computed keys and
// class-member projections cannot erase the name mutation.
inline std::optional<EvaluationFailure> NameSettingRefusal(
    const analysis::ValueProgram& graph, analysis::OpId id, bool projected = false, SourceContract contract = kSourceContract) {
  const auto& op = graph.ops[id.value];
  if (op.life != analysis::ValueLife::kLive) return {};
  auto naming = analysis::PropertyNameSetting::kNone;
  if (projected) if (const auto* named = std::get_if<analysis::ValueOwnWrite>(&op.operation))
    naming = named->name_setting;
  // Named definitions are checked by LiteralPlan and the family naming proof.
  // Computed keys still require an independent key-domain proof.
  if (const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation)) naming = computed->name_setting;
  if (naming == analysis::PropertyNameSetting::kNone ||
      (!projected && ComputedFunctionNames(contract))) return {};
  EvaluationEvidence witness;
  witness.obligation = EvaluationObligation::kPlan;
  witness.location = OperationLocation(graph, id);
  witness.plan_cause = LiteralError::kNameSettingProof;
  return EvaluationFailure{EvaluationError::kUnsupportedOperation, witness};
}
inline std::optional<EvaluationFailure> CallSpreadRefusal(
    const analysis::ValueProgram& graph, analysis::OpId id, SourceContract contract) {
  const auto& op = graph.ops[id.value];
  const auto* call = std::get_if<analysis::ValueInvoke>(&op.operation);
  if (op.life != analysis::ValueLife::kLive || !call ||
      call->form != analysis::CallArgumentForm::kApplyArray) return {};
  if (CallSpread(contract) == CallSpreadSemantics::kPrivateArgumentsV1) return {};
  EvaluationEvidence witness;
  witness.location = OperationLocation(graph, id);
  witness.plan_cause = CallSpreadError::kPremise;
  return EvaluationFailure{EvaluationError::kUnsupportedOperation, witness};
}
// Only the ISA-layout ordinary wide call has the approved asm-stub deviation.
inline std::optional<EvaluationFailure> WideRangeRefusal(
    const analysis::ValueProgram& graph, analysis::OpId id, SourceContract contract) {
  const auto& op = graph.ops[id.value];
  const auto* call = std::get_if<analysis::ValueInvoke>(&op.operation);
  if (op.life != analysis::ValueLife::kLive || !call ||
      call->range_semantics != analysis::RangeCallSemantics::kIsaLayout ||
      WideRangeCalls(contract)) return {};
  EvaluationEvidence witness;
  witness.location = OperationLocation(graph, id);
  witness.input_check = EvaluationInputCheck::kWideRangePremise;
  return EvaluationFailure{EvaluationError::kUnsupportedOperation, witness};
}
inline std::optional<EvaluationFailure> DynamicImportRefusal(
    const analysis::ValueProgram& graph, analysis::OpId id, SourceContract contract) {
  const auto& op=graph.ops[id.value];
  if(op.life!=analysis::ValueLife::kLive || !analysis::IsValueOperation<analysis::ValueDynamicImport>(op.operation) ||
      (DynamicImports(contract) && ModuleNamespaces(contract))) return {};
  EvaluationEvidence witness;witness.obligation=EvaluationObligation::kPlan;
  witness.location=OperationLocation(graph,id);witness.input_check=EvaluationInputCheck::kDynamicImportPremise;
  return EvaluationFailure{EvaluationError::kUnsupportedOperation,witness};
}
inline EvaluationEvidence EvaluationAt(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId id, EvaluationObligation obligation) {
  EvaluationEvidence result; result.obligation = obligation;
  result.location = OperationLocation(graph, id);
  if (id.value < plan.operations.size()) {
    const auto& placement = plan.operations[id.value];
    result.placement = placement.kind; result.temporary = placement.temporary;
    result.actual_consumer = placement.consumer;
    if (placement.consumer && placement.consumer->value < graph.uses.size())
      if (const auto* owner = std::get_if<analysis::OpId>(&graph.uses[placement.consumer->value].owner))
        result.actual_owner = OperationLocation(graph, *owner);
  }
  return result;
}

// The successful hot loops keep only the failing site's identity and exact
// placement snapshot. Translate to source/working coordinates on refusal.
class EvaluationDiagnostic {
 public:
  explicit EvaluationDiagnostic(const analysis::ValueProgram& graph) : graph_(graph) {}

  void At(const EvaluationPlan& plan, analysis::OpId id, EvaluationObligation obligation) {
    Reset();
    site_.emplace(Site{id, obligation,
        id.value < plan.operations.size() ? std::optional{plan.operations[id.value]} : std::nullopt});
  }

  void Reset() {
    site_.reset();
    detail_.reset();
  }

  void Obligation(EvaluationObligation obligation) {
    if (site_ && !detail_) site_->obligation = obligation;
    else Edit().obligation = obligation;
  }

  void ExpectOperand(analysis::UseId use, analysis::OpId owner, bool report_use = false) {
    site_->expected_consumer = use;
    site_->expected_owner = owner;
    if (report_use) site_->use = use;
  }

  void Use(std::optional<analysis::UseId> use) {
    if (site_ && !detail_) site_->use = use;
    else Edit().use = use;
  }

  void ExpectTemporary(std::optional<TemporaryReason> temporary) {
    if (site_ && !detail_) site_->expected_temporary = temporary;
    else Edit().expected_temporary = temporary;
  }

  void ExpectConsumer(std::optional<analysis::UseId> use) {
    if (site_ && !detail_) site_->expected_consumer = use;
    else Edit().expected_consumer = use;
  }

  EvaluationEvidence& Edit() {
    if (!detail_) detail_.emplace(Get());
    return *detail_;
  }

  EvaluationEvidence Get() const {
    if (detail_) return *detail_;
    EvaluationEvidence result;
    if (!site_) return result;
    const auto& site = *site_;
    result.location = OperationLocation(graph_, site.id);
    result.obligation = site.obligation;
    result.use = site.use;
    result.expected_consumer = site.expected_consumer;
    result.expected_temporary = site.expected_temporary;
    if (site.expected_owner) result.expected_owner = OperationLocation(graph_, *site.expected_owner);
    if (const auto& placement = site.placement) {
      result.placement = placement->kind;
      result.temporary = placement->temporary;
      result.actual_consumer = placement->consumer;
      if (placement->consumer && placement->consumer->value < graph_.uses.size())
        if (const auto* owner = std::get_if<analysis::OpId>(&graph_.uses[placement->consumer->value].owner))
          result.actual_owner = OperationLocation(graph_, *owner);
    }
    return result;
  }

 private:
  struct Site {
    analysis::OpId id;
    EvaluationObligation obligation;
    std::optional<OpEvaluation> placement;
    std::optional<analysis::UseId> use, expected_consumer;
    std::optional<analysis::OpId> expected_owner;
    std::optional<TemporaryReason> expected_temporary;
  };

  const analysis::ValueProgram& graph_;
  std::optional<Site> site_;
  std::optional<EvaluationEvidence> detail_;
};
} // namespace abcd::source
#endif
