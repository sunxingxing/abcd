#ifndef ABCD_SOURCE_LITERAL_FIELD_FOREST_H_
#define ABCD_SOURCE_LITERAL_FIELD_FOREST_H_
#include "evaluation_plan.h"
#include "tree_checks.h"
namespace abcd::source {
struct EvaluationSequence;
struct LiteralFieldCandidates {
  std::vector<LiteralFieldObject> objects;
  std::vector<std::optional<analysis::OpId>> executions, roots, children;
};
// A private-construction/call census, NOT relocation permission. In particular
// it supplies the real throwing execution scope for pure definition consumers.
LiteralFieldCandidates IndexLiteralFieldCandidates(
    const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
void BuildLiteralFieldForests(const analysis::ValueProgram&, EvaluationPlan&,
                              TreeCheckBudget&);
void VerifyLiteralFieldForests(const analysis::ValueProgram&,
                               const EvaluationPlan&, TreeCheckBudget&);
// Staged indexed, computed and copied own definitions need native literal
// syntax; an assignment statement cannot reproduce their effect.
bool RequiresNativeObjectLiteral(const analysis::ValueProgram&,
    const LiteralPlan&, const ObjectInit&, TreeCheckBudget&);
bool NormalExpressionRoot(const analysis::ValueOp&, const OpEvaluation&);
bool NormalDiscardedExpression(const analysis::ValueOp&, const OpEvaluation&);
inline bool EagerCallArgument(const analysis::ValueOp& operation, const analysis::OperandUse& use) {
  const auto* invoke = std::get_if<analysis::ValueInvoke>(&operation.operation);
  return invoke && invoke->form == analysis::CallArgumentForm::kRegisters &&
      use.role == analysis::OperandRole::kArgument;
}
bool NormalLiteralPrefixField(const analysis::ValueOp&);
struct NormalLiteralReplay {
  std::vector<std::optional<analysis::OpId>> next, previous_field;
};
// The ordinary traversal replays the prefix chain against the original
// event order, with each subtree bounded by its previous field or allocation.
NormalLiteralReplay IndexNormalLiteralPrefixes(
    const analysis::ValueProgram&, const EvaluationPlan&, const EvaluationSequence&, TreeCheckBudget&);
inline bool LiteralFieldPrefix(const EvaluationPlan& plan, analysis::OpId id) {
  if (id.value < plan.literal_fields.prefix_fields.size() &&
      plan.literal_fields.prefix_fields[id.value])
    return true;
  const auto peer = GuardedPeer(plan, id);
  return peer && !GuardedInput(plan, id) &&
         peer->value < plan.literal_fields.prefix_fields.size() &&
         plan.literal_fields.prefix_fields[peer->value].has_value();
}
}  // namespace abcd::source
#endif
