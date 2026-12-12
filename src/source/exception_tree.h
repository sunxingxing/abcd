// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_TREE_H_
#define ABCD_SOURCE_EXCEPTION_TREE_H_

#include "exception_control.h"
#include "for_of_emission.h"
#include "function_tree.h"

namespace abcd::source {
struct ExceptionResultStages;
// Borrowed for this construction/verification call; fresh TreeFlow owns its
// derived index. Committed shared-use plans supply this view automatically.
struct ResultStageTreeInput {
  const ExceptionResultStages& stages;
  analysis::WorkBlockId entry;
};
struct ExceptionTreeInput {
  const abc::MethodBody& body;
  // Copy the small borrowed-view descriptor; its referents remain owner-held.
  analysis::PhasedValueInput input;
  const ExceptionPlan& regions;
  const ExceptionControl& control;
  std::optional<ForOfEvaluationInput> for_of;
  std::optional<ResultStageTreeInput> result_stages;
  std::optional<abc::CodeOffset> generator_invocation_end;
  bool ark_async_generator_return = false;

  [[nodiscard]] std::optional<analysis::CatchScope> ExpressionCatchScope(const analysis::ValueProgram& graph,
      analysis::OpId operation) const {
    const auto site = graph.phases[graph.ops[operation.value].block.value].instruction.value;
    return control.ForwardedScope(regions.layout.scopes[site]);
  }
};
// The evaluation plan owns normal checkpoints for a committed saved-result
// composition. Explicit caller input remains authoritative and is compared
// canonically by IndexExceptionResultStages during construction/verification.
inline ExceptionTreeInput WithResultStages(const ExceptionTreeInput& input, const EvaluationPlan& plan) {
  auto result = input;
  if (plan.result_saved && !result.result_stages)
    result.result_stages.emplace(ResultStageTreeInput{plan.result_saved->stages, plan.result_saved->stages.entry});
  return result;
}
// Resolve projection provenance at the AST boundary. A projected arc number is
// never an original EdgeId; a try-wrapper continuation has no bytecode edge.
inline std::optional<TreeOrigin> ExceptionArcOrigin(const ExceptionTreeInput& input,
    ControlArcId projected) {
  if (projected.value >= input.control.arcs.size() ||
      projected.value >= input.control.skeleton.edges.size()) return {};
  if (const auto original = input.control.arcs[projected.value].edge) return EdgeOrigin{*original};
  const auto source = input.control.skeleton.edges[projected.value].owner;
  if (source.value >= input.control.units.size()) return {};
  const auto* region = std::get_if<TryControlUnit>(&input.control.units[source.value]);
  if (region) return TryOrigin{region->region};
  if (const auto* exit = std::get_if<TryExitUnit>(&input.control.units[source.value])) {
    if (const auto* owner = std::get_if<analysis::TryId>(&exit->source)) return TryOrigin{*owner};
  }
  return {};
}
inline std::optional<analysis::WorkBlockId> ExceptionNodeBlock(const ExceptionTreeInput& input,
    ControlNodeId projected) {
  if (projected.value >= input.control.units.size()) return {};
  const auto& unit = input.control.units[projected.value];
  if (const auto* phase = std::get_if<PhaseControlUnit>(&unit)) return phase->block;
  if (const auto* region = std::get_if<TryControlUnit>(&unit);
      region && region->region.value < input.regions.regions.size())
    return input.regions.regions[region->region.value].body;
  return {};
}
// A forward label owns a lexical transfer. The projected arc's phi copies
// remain on the original edge, and a terminal try port keeps its try identity.
inline std::optional<TreeOrigin> RegionTransferOrigin(const ControlPlan& plan, ControlId id,
    const RegionTransfer& transfer, const ExceptionTreeInput* exceptions,
    const ForOfEmissionView* iteration) {
  if (const auto* edge = std::get_if<analysis::EdgeId>(&transfer.source)) {
    if (!exceptions) return EdgeOrigin{*edge};
    if (const auto origin = ExceptionArcOrigin(*exceptions, {edge->value})) return origin;
    if (iteration && edge->value < plan.edges.size()) {
      const auto owner = plan.edges[edge->value].owner;
      if (const auto* action = iteration->closes[owner.value]; action && action->transfer == id)
        return EdgeOrigin{action->edge};
    }
    return {};
  }
  if (const auto* terminal = std::get_if<analysis::WorkBlockId>(&transfer.source)) {
    if (!exceptions) return BlockExitOrigin{*terminal};
    if (terminal->value >= exceptions->control.units.size()) return {};
    const auto& unit = exceptions->control.units[terminal->value];
    // An entire try can complete into an enclosing forward label just like
    // one of its exit ports. Neither terminal owns an additional VM edge.
    if (const auto* wrapper = std::get_if<TryControlUnit>(&unit)) return TryOrigin{wrapper->region};
    if (const auto* exit = std::get_if<TryExitUnit>(&unit)) return TryOrigin{exit->region};
    if (const auto* phase = std::get_if<PhaseControlUnit>(&unit)) return BlockExitOrigin{phase->block};
    if (const auto* close = std::get_if<ProtocolCloseUnit>(&unit); close && iteration &&
        terminal->value < iteration->closes.size()) {
      const auto& action = iteration->closes[terminal->value];
      if (action && action->entry == close->entry && action->pending == close->pending)
        return EdgeOrigin{action->edge};
    }
    return {};
  }
  const auto projected = plan.loops[std::get<LoopId>(transfer.source).value].header;
  const auto block = exceptions ? ExceptionNodeBlock(*exceptions, {projected.value})
                               : std::optional{projected};
  if (block) return LoopOrigin{*block};
  return {};
}
// A certified decision region can carry ordinary control or an expression
// selection. Only the latter can hide its arms behind a single expression.
template <typename Selection>
bool DecisionStatementRegion(const ControlPlan& plan, ControlId at, DecisionPrefix prefix,
    const ExceptionTreeInput* exceptions, Selection selection) {
  if (prefix != DecisionPrefix::kRegion) return false;
  const auto& node = plan.nodes[at.value];
  if (!std::holds_alternative<std::monostate>(node.synthetic)) return true;
  if (exceptions && (at.value >= exceptions->control.units.size() ||
      !std::holds_alternative<PhaseControlUnit>(exceptions->control.units[at.value]))) return true;
  return node.arms && !selection(node);
}
// Native enumeration draft: no conversion to ConstructedFunction is provided.
// It retains TreeFlow/OriginalFlow and passed the initial recovery projection;
// callable/family admission and every later projection still reverify.
struct ForInTreeDraft {
  FunctionTree tree;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  TreeFlow flow;
};
[[nodiscard]] std::variant<ForInTreeDraft, FunctionTreeFailure> BuildForInTreeDraft(
    const analysis::ValueProgram&, const ExceptionTreeInput&, const EvaluationPlan&,
    FunctionSyntax, ExpressionConstants, analysis::SemanticBudget = {});
// Unpublished: TreeFlow only. No OriginalFlow/recovery or publication factory.
struct ForOfTreeDraft {
  FunctionTree tree;
  std::size_t allocated_bytes=0;
  std::uint64_t work=0;
  TreeFlow flow;
};
std::variant<ForOfTreeDraft,FunctionTreeFailure> BuildForOfTreeDraft(
    const analysis::ValueProgram&,const ExceptionTreeInput&,const EvaluationPlan&,
    FunctionSyntax,ExpressionConstants,analysis::SemanticBudget = {});
// Deliberately distinct from a publication receipt: original phase/control,
// evaluation and independent tree correspondence are checked. Callable ABI,
// same-file constant resolution and family enclosure still need admission.
// No VerifiedFunction or source receipt follows from this draft alone.
struct ExceptionFunctionDraft {
  FunctionTree tree;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::optional<TreeFlow> flow;
  std::optional<BindingPlan> class_bindings;
  std::vector<std::optional<ExprId>> class_expressions;
  std::size_t released_bytes = 0; // Function-only builder scratch included in allocated_bytes.
};
[[nodiscard]] std::variant<ExceptionFunctionDraft, FunctionTreeFailure>
BuildExceptionFunctionDraft(const analysis::ValueProgram& graph,
    const ExceptionTreeInput& exceptions, const EvaluationPlan& evaluation,
    FunctionSyntax syntax, ExpressionConstants constants,
    analysis::SemanticBudget budget = {}, const IncomingCaptureTree* incoming = nullptr,
    FunctionSyntax* failed_syntax = nullptr);
}  // namespace abcd::source
#endif
