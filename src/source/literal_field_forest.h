// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LITERAL_FIELD_FOREST_H_
#define ABCD_SOURCE_LITERAL_FIELD_FOREST_H_
#include <algorithm>
#include "assignment_values.h"
#include "tree_checks.h"
namespace abcd::source {
struct EvaluationSequence;
struct LiteralFieldCandidates {
  std::vector<LiteralFieldObject> objects;
  std::vector<std::optional<analysis::OpId>> executions, roots;
  // Indexed by field definition. The occurrence identifies the child and is
  // the exact input used by both candidate discovery and composition.
  std::vector<std::optional<analysis::UseId>> child_inputs;
  // Indexed by allocation. A retained object is saved after its final write.
  // Every external observation must follow that successful write.
  std::vector<std::optional<analysis::OpId>> retained_ends;
};
// A private-construction/call census, NOT relocation permission. In particular
// it supplies the real throwing execution scope for pure definition consumers.
LiteralFieldCandidates IndexLiteralFieldCandidates(
    const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
// Returns whether the plan had a candidate but could not publish a forest.
bool BuildLiteralFieldForests(const analysis::ValueProgram&, EvaluationPlan&,
                             TreeCheckBudget&);
void VerifyLiteralFieldForests(const analysis::ValueProgram&,
                               const EvaluationPlan&, TreeCheckBudget&);
// A saved expression can absorb former field prefixes within its verified
// interval. Replace only their ordered rows and reverse lookup, retaining
// the original field membership until the caller's independent replay ends.
class SavedLiteralFieldPrefixes {
 public:
  explicit SavedLiteralFieldPrefixes(LiteralFields& fields) : fields_(fields) {}
  SavedLiteralFieldPrefixes(const SavedLiteralFieldPrefixes&) = delete;
  SavedLiteralFieldPrefixes& operator=(const SavedLiteralFieldPrefixes&) = delete;
  ~SavedLiteralFieldPrefixes();
  void Absorb(const EvaluationPlan&, TreeCheckBudget&);
  std::size_t RetainedBytes() const { return retained_bytes_; }
  std::size_t ReplacedBytes() const { return replaced_bytes_; }
  void Accept() { accepted_ = true; }

 private:
  struct Rows {
    std::vector<LiteralFieldRange> fields;
    std::vector<analysis::OpId> prefixes;
    std::vector<std::optional<analysis::OpId>> owners;
    std::size_t Bytes() const;
  };
  LiteralFields& fields_;
  std::optional<Rows> prior_;
  std::size_t retained_bytes_ = 0, replaced_bytes_ = 0;
  bool accepted_ = false;
};
bool NormalExpressionRoot(const analysis::ValueOp&, const OpEvaluation&);
bool NormalDiscardedExpression(const analysis::ValueOp&, const OpEvaluation&);
bool DiscardedArgumentEffect(const analysis::ValueOp&, const OpEvaluation&);
// Admits an unowned source assignment as an effect with no result obligation.
bool ArgumentWriteEffect(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId);
bool LinearArgumentEffect(const analysis::ValueOp&, const OpEvaluation&);
// A locally completed literal is kept out of the ordinary effect-prefix
// index. Its actual argument may still save it with the entire construction.
std::optional<analysis::OpId> ArgumentLiteralSave(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::UseId argument, TreeCheckBudget&);
// A completed assignment can consume its saved RHS after other argument prefixes.
std::optional<analysis::OpId> ArgumentAssignmentSave(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::UseId argument);
// A later argument cannot own a save whose value any earlier argument needs.
bool ArgumentSnapshotReadsFollow(const analysis::ValueProgram&, const EvaluationPlan&,
    analysis::OpId save, analysis::UseId argument, TreeCheckBudget&);
// A discarded or saved prefix may read a snapshot prepared immediately
// before it in the original effect sequence. This query establishes only
// their value dependency. The caller proves the interval and catch behavior.
template<class Match, class Budget>
std::optional<analysis::OpId> ArgumentPrefixSnapshot(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId consumer, Match match, Budget& budget) {
  if (consumer.value >= graph.ops.size()) return {};
  const auto& parent = graph.ops[consumer.value];
  for (std::uint32_t i = 0; i < parent.use_count; ++i) {
    budget.Step();
    const analysis::UseId use{parent.first_use.value + i};
    const auto producer = EvaluationProducer(graph, plan, use);
    if (producer && plan.operations[producer->value].temporary &&
        NormalExpressionRoot(graph.ops[producer->value], plan.operations[producer->value]) && match(*producer))
      return producer;
  }
  return {};
}
// Wiring of the two original events. The family authorizes the native
// receiver check separately, and the corridor still owns order and catches.
std::optional<analysis::OpId> ReceiverArgumentLoad(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId check);
// Reads must stay behind the snapshot assignment. Walk the original def-use
// links of this private value so earlier operands cannot see an uninitialized
// source temporary. Canonical alias copies are visited once, without an index.
std::optional<analysis::UseId> FirstReceiverArgumentUse(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId load, analysis::OpId check, TreeCheckBudget&);
bool ReceiverArgumentPrefix(const analysis::ValueProgram&, const EvaluationPlan&,
    std::span<const analysis::OpId>, std::size_t index, analysis::UseId, TreeCheckBudget&);
inline bool EagerCallArgument(const analysis::ValueOp& operation, const analysis::OperandUse& use) {
  const auto* invoke = std::get_if<analysis::ValueInvoke>(&operation.operation);
  return invoke && invoke->form == analysis::CallArgumentForm::kRegisters &&
      use.role == analysis::OperandRole::kArgument;
}
inline bool FirstEagerCallArgument(const analysis::ValueOp& operation, analysis::UseId argument) {
  const auto& invoke = std::get<analysis::ValueInvoke>(operation.operation);
  return argument.value - operation.first_use.value == operation.use_count - invoke.arguments;
}
bool NormalLiteralPrefixField(const analysis::ValueOp&);
void IndexLiteralFieldSelections(LiteralFields&, TreeCheckBudget&);
void VerifyLiteralFieldSelectionIndex(const LiteralFields&, TreeCheckBudget&);
inline std::span<const LiteralFieldSelection> LiteralSelectionsForField(const EvaluationPlan& plan, analysis::OpId field) {
  const auto& rows = plan.literal_fields.selections;
  const auto range = std::ranges::equal_range(rows, field, {}, &LiteralFieldSelection::field);
  return {range.begin(), range.end()};
}
inline const DiscardedSelection* FindLiteralFieldSelection(const EvaluationPlan& plan, analysis::OpId branch) {
  const auto& fields = plan.literal_fields;
  const auto key = [&](std::size_t index) { return fields.selections[index].selection.branch; };
  const auto found = std::ranges::lower_bound(fields.branches, branch, {}, key);
  return found != fields.branches.end() && key(*found) == branch ? &fields.selections[*found].selection : nullptr;
}
inline bool LiteralSelectionRoot(const EvaluationPlan& plan, analysis::OpId id) {
  return std::ranges::binary_search(plan.literal_fields.selection_roots, id);
}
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
