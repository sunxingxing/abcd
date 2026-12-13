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
    const analysis::ValueProgram&, const EvaluationPlan&);
// Returns whether the plan had a candidate but could not publish a forest.
bool BuildLiteralFieldForests(const analysis::ValueProgram&, EvaluationPlan&);
void VerifyLiteralFieldForests(const analysis::ValueProgram&,
                               const EvaluationPlan&);
// A saved expression can absorb former field prefixes within its verified
// interval. Replace only their ordered rows and reverse lookup, retaining
// the original field membership until the caller's independent replay ends.
class SavedLiteralFieldPrefixes {
 public:
  explicit SavedLiteralFieldPrefixes(LiteralFields& fields) : fields_(fields) {}
  SavedLiteralFieldPrefixes(const SavedLiteralFieldPrefixes&) = delete;
  SavedLiteralFieldPrefixes& operator=(const SavedLiteralFieldPrefixes&) = delete;
  ~SavedLiteralFieldPrefixes();
  void Absorb(const EvaluationPlan&);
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
    const EvaluationPlan&, analysis::UseId argument);
// A completed assignment can consume its saved RHS after other argument prefixes.
std::optional<analysis::OpId> ArgumentAssignmentSave(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::UseId argument);
// A later argument cannot own a save whose value any earlier argument needs.
bool ArgumentSnapshotReadsFollow(const analysis::ValueProgram&, const EvaluationPlan&,
    analysis::OpId save, analysis::UseId argument);
// A discarded or saved prefix may read a snapshot prepared immediately
// before it in the original effect sequence. This query establishes only
// their value dependency. The caller proves the interval and catch behavior.
template<class Match>
std::optional<analysis::OpId> ArgumentPrefixSnapshot(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId consumer, Match match) {
  if (consumer.value >= graph.ops.size()) return {};
  const auto& parent = graph.ops[consumer.value];
  for (std::uint32_t i = 0; i < parent.use_count; ++i) {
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
// Within one scheduling pass, an Inline ownership edge is never withdrawn.
// Compress checked paths to their current endpoint, which can acquire a
// consumer later. A retry or verification uses its own index.
class ReceiverArgumentUses {
 public:
  ReceiverArgumentUses(const analysis::ValueProgram& graph, const EvaluationPlan& plan)
      : graph_(graph), plan_(plan) {}
  std::optional<analysis::UseId> First(analysis::OpId load, analysis::OpId check);
  bool MatchesPrefix(std::span<const analysis::OpId>, std::size_t, analysis::UseId);

 private:
  std::optional<analysis::UseId> Argument(analysis::UseId);
  std::optional<analysis::UseId> Next(analysis::UseId) const;
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& plan_;
  std::vector<std::optional<analysis::UseId>> endpoints_;
};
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
void IndexLiteralFieldSelections(LiteralFields&);
void VerifyLiteralFieldSelectionIndex(const LiteralFields&);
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
    const analysis::ValueProgram&, const EvaluationPlan&, const EvaluationSequence&);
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
