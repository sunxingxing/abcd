// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/selection_scope.h"
#include "../../../src/source/selection_scope_meet.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/phase_evaluation.h"
#include "../../../src/source/phase_corridor.h"
#include "../../../src/source/phase_predicate_prefix.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/source_variables.h"
#include "../../../src/source/flow_motion.h"
#include "../../../src/source/exception_stage_recovery.h"
#include "../../../src/source/logical_evaluation.h"
#include "../../../src/source/phased_selection_paths.h"
#include "../../../src/source/reference_arguments.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/arithmetic_semantics.h"
#include <string_view>

// Phased composition across a committed selection (call-references.md §5.4).
// Base: try { r = obj.f(1 + (c ? x : y)); } catch { return; } return r;
// Each variant breaks exactly one obligation of the shared order proof.
namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
void CheckSelectedBase() {
  ValueProgram graph;
  graph.ops.resize(3);
  graph.ops[2].operation = ValueNamedRead{{0}};
  graph.uses.push_back({OpId{2}, OperandRole::kBase, ReadPurpose::kOperand, ValueId{0}, {}, {}, {}, {}});
  EvaluationPlan plan;
  plan.operations.resize(3);
  plan.operations[1] = {EvaluationKind::kInline, UseId{0}, {}};
  PhaseSelectionOperand row{};
  row.owner = PhaseCallReference{{0}, {1}};
  row.execution = {2};
  row.separate_stages = true;
  test::Check(!RetainSelectedBase(graph, plan, row));
  plan.exception_stage_domain = ExceptionStageDomain::kUniform;
  row.separate_stages = false;
  test::Check(!RetainSelectedBase(graph, plan, row));
  row.separate_stages = true;
  graph.uses[0].role = OperandRole::kArgument;
  test::Check(!RetainSelectedBase(graph, plan, row));
  graph.uses[0].role = OperandRole::kBase;
  row.ancestors.push_back({{0},{2}});
  test::Check(!RetainSelectedBase(graph, plan, row));
  row.ancestors.clear();
  test::Check(row.execution == OpId{2} && plan.operations[1].kind == EvaluationKind::kInline);
  test::Check(RetainSelectedBase(graph, plan, row));
  test::Check(row.execution == OpId{1} && plan.operations[1].kind == EvaluationKind::kRoot &&
              !plan.operations[1].consumer);
  test::Check(!RetainSelectedBase(graph, plan, row));
}
enum class Variant {
  kCondition, kConditionCopies, kConditionForeign, kConditionEscape,
  kMixedCondition, kMixedCopies, kMixedSplit, kMixedForeign, kMixedEscape,
  kMixedSpan, kMixedSpanCopies, kMixedSpanSplit,
  kForwardedArm, kForwardedArmCopies, kForwardedArmEffect,
  kBase, kForeignBefore, kForeignAfterJoin, kCallOutsideTry, kCatchCopies, kUniformCopies,
  kExtraUse,  // The callee value is observed again after the call.
  kSelectionInput,  // One retained getter feeds both predicate and selected arm.
  kSelectionCopy,  // Equivalent register copies of that retained input.
  kSelectionForeign,  // Its evaluation is separated by an unrelated getter.
  kSelectionEscape,  // The input is also observed outside the selection.
  kSelectionValue,  // Already complete value call; preserve its original snapshots.
  kLaterEager, kLaterEagerCopy, kLaterEagerSplit, kLaterEagerForeign,
  kDirectEager, kDirectEagerCopy, kDirectEagerSplit, kDirectEagerForeign, kDirectEagerOutsideTry,
  kChain,     // A chain of Binaries over the selection, each split by a foreign getter.
  kPureChain  // A run of pure (non-event) typeof wrappers over the selection's Binary.
};
void CorridorCoordinatesAndStorage() {
  for (const std::uint32_t count : {1U, 200U, 201U, 400U, 800U}) {
    const auto loop = 2 * count;
    ValueProgram graph;
    graph.blocks.resize(loop + 2);
    graph.phases.resize(graph.blocks.size());
    graph.ops.resize(graph.blocks.size());
    EvaluationPlan plan;
    plan.flow = EvaluationFlow::kPhased;
    plan.operations.resize(graph.ops.size());
    for (std::uint32_t i = 0; i < graph.blocks.size(); ++i) {
      auto& block = graph.blocks[i];
      block.first_op = OpId{i}; block.op_count = 1;
      auto& op = graph.ops[i];
      op.block = WorkBlockId{i}; op.normal = LanguageEffect::kHeapRead;
      plan.operations[i].kind = i == count ? EvaluationKind::kAlias : EvaluationKind::kRoot;
      if (i + 1 == count || i + 1 == loop) continue;
      block.first_edge = EdgeId{static_cast<std::uint32_t>(graph.edges.size())}; block.edge_count = 1;
      graph.edges.push_back({{i}, {i == loop + 1 ? loop : i + 1}, FlowEdgeKind::kFallthrough, 0});
    }
    std::size_t extent = 0;
    const PhaseCorridors corridors(graph, plan, extent);
    test::Check(extent == loop + 1);
    test::Check(corridors.EffectBase(OpId{count - 1}) == 0 && corridors.EffectsBefore(OpId{count - 1}) == count - 1);
    test::Check(corridors.EffectBase(OpId{loop - 1}) == count + 1);
    test::Check(corridors.EffectsBefore(OpId{loop - 1}) == (count == 1 ? 0 : count - 2));
    test::Check(!corridors.EffectBase(OpId{loop}) && !corridors.BeforeInSequence(OpId{loop}, OpId{loop + 1}));
    test::Check(!corridors.BeforeInSequence(OpId{count - 1}, OpId{count}));
    if (count > 1) test::Check(corridors.BeforeInSequence(OpId{count}, OpId{loop - 1}));
  }
}
void CatchAtNonthrowingAnchor() {
  const OpId producer{0}, anchor{1};
  ValueProgram graph;
  graph.blocks = {{producer, 1, {}, 0}, {anchor, 1, {}, 0}};
  graph.phases = {{{0}, {0}, ExceptionPhase::kBefore}, {{1}, {1}, ExceptionPhase::kBefore}};
  graph.ops.resize(2);
  graph.ops[0].block = {0};
  graph.ops[0].operation = ValueInvoke{};
  graph.ops[0].exceptional = ExceptionalCompletion::kMayThrow;
  graph.ops[1].block = {1};
  graph.ops[1].operation = ValueBranch{};
  graph.exceptional_exits.push_back({producer, {}, LanguageEffect::kNone, {}});

  EvaluationPlan plan;
  plan.flow = EvaluationFlow::kPhased;
  plan.operations.resize(2);
  ExceptionRegions layout;
  layout.scopes.resize(2);
  const auto permits = [&](const ExceptionRegions* proof) {
    const ScopedExceptionLayout checked(graph, proof);
    PhaseCorridors corridors(graph, plan);
    return corridors.PreservesCatchAt(producer, anchor);
  };
  test::Check(!permits(nullptr));
  test::Check(permits(&layout));                     // Both operations are outside a try.
  const CatchScope body{{0}, CatchPart::kProtected};
  layout.regions.resize(2);
  layout.scopes = {body, body};
  test::Check(!permits(&layout));                    // Actual dispatch disagrees with the layout.
  graph.exceptional_exits[0].handler = ValueHandler{{{0}, {}, {}}, {}};
  test::Check(permits(&layout));
  layout.scopes[1] = CatchScope{{0}, CatchPart::kHandler};
  test::Check(!permits(&layout));                    // The catch body cannot use its own handler.
  layout.scopes[1] = CatchScope{{1}, CatchPart::kProtected};
  test::Check(!permits(&layout));                    // A sibling try handles different errors.
  layout.scopes[1] = std::nullopt;
  test::Check(!permits(&layout));                    // A normal edge may leave the original try.
  layout.scopes[1] = body;
  plan.phis.emplace();
  plan.phis->bundles.push_back({EdgeId{0}, 0, 1, {}, {}});
  plan.phis->projection.push_back(PhiCopyUse::kRetained);
  plan.exceptions.emplace();
  plan.exceptions->placements.push_back(ThrowCopies{{}, producer, {}});
  test::Check(!permits(&layout));                    // The throw still needs a Before save.

  const PhaseCorridors corridors(graph, plan);
  ExceptionCopyEmission emission;
  test::Check(corridors.KeepsOriginalSave(producer, emission));
  test::Check(!corridors.KeepsOriginalSave(anchor, emission));
  emission.bundles = {0};
  emission.groups.push_back({producer, producer, {}, 0, 0, 1});
  test::Check(corridors.KeepsOriginalSave(producer, emission));
  emission.groups.front().entry = anchor;
  test::Check(!corridors.KeepsOriginalSave(producer, emission));
  emission.groups.front().entry = producer;
  emission.groups.front().position = StagePosition::kAfterOperands;
  test::Check(!corridors.KeepsOriginalSave(producer, emission));
}
void InlineRootWalkStorage() {
  for (const std::uint32_t depth : {1U, 200U, 201U, 400U, 800U}) {
    for (const bool reverse : {false, true}) {
      ValueProgram graph;
      EvaluationPlan plan;
      const auto id = [&](std::uint32_t at) { return OpId{reverse ? depth - at : at}; };
      graph.ops.resize(depth + 1);
      plan.operations.resize(graph.ops.size());
      graph.ops[id(depth).value].operation = ValueInvoke{};
      for (std::uint32_t at = 0; at < depth; ++at) {
        graph.uses.emplace_back(id(at + 1), OperandRole::kArgument, ReadPurpose::kOperand, SpecialValue::kUndefined);
        plan.operations[id(at).value] = {EvaluationKind::kInline, UseId{at}, {}};
      }
      std::vector<std::optional<UseId>> root_inputs(graph.ops.size()), argument_inputs(graph.ops.size());
      const auto roots = IndexPhaseInlineRoots(graph, plan, root_inputs, argument_inputs);
      for (std::uint32_t at = 0; at < depth; ++at) {
        test::Check(roots[id(at).value] == id(depth));
        test::Check(root_inputs[id(at).value] == UseId{depth - 1});
        test::Check(argument_inputs[id(at).value] == UseId{depth - 1});
      }
      graph.uses.emplace_back(id(0), OperandRole::kInput, ReadPurpose::kOperand, SpecialValue::kUndefined);
      plan.operations[id(depth).value] = {EvaluationKind::kInline, UseId{depth}, {}};
      bool refused = false;
      try { (void)IndexPhaseInlineRoots(graph, plan); }
      catch (EvaluationError error) { refused = error == EvaluationError::kOwnership; }
      test::Check(refused);
    }
  }
}
struct NestedInputs {
  std::vector<std::optional<UseId>> edges;
  std::vector<std::uint32_t> copies, leaves;
  NestedInputs(const ValueProgram& graph, const EvaluationPlan& plan)
      : edges(graph.edges.size()), copies(graph.edges.size()), leaves(graph.values.size()) {
    for (const auto& bundle : plan.phis->bundles) {
      const auto edge = std::get<EdgeId>(bundle.incoming).value;
      copies[edge] = static_cast<std::uint32_t>(bundle.schedule.steps.size());
      if (!bundle.schedule.temporaries) edges[edge] = bundle.expression_input;
    }
    for (const auto& use : graph.uses) {
      if (use.life != ValueLife::kLive) continue;
      if (const auto* owner = std::get_if<ValueId>(&use.owner)) ++leaves[owner->value];
    }
  }
  PhaseSelectionInputs View() const { return {edges, copies, leaves}; }
};
void SparseNestedSelectionStorage() {
  for (const auto count : {200U, 201U, 400U, 800U}) {
    ValueProgram graph;
    graph.blocks.resize(count);
    graph.phases.resize(count);
    for (std::uint32_t i = 0; i + 1 < count; ++i) {
      graph.blocks[i].first_edge = EdgeId{i};
      graph.blocks[i].edge_count = 1;
      graph.edges.push_back({{i}, {i + 1}, FlowEdgeKind::kFallthrough, 0});
    }
    EvaluationPlan plan{};
    plan.flow = EvaluationFlow::kPhased;
    plan.phis.emplace();
    const NestedInputs inputs(graph, plan);
    // The corridor borrows its edge and Phi indexes and never publishes a
    // path or claims a leaf. Its only working storage is normal postorder.
    constexpr auto traversal_per_block = 2 * sizeof(WorkBlockId) + sizeof(std::uint32_t) + sizeof(std::uint8_t);
    constexpr std::size_t prior_storage = sizeof(SelectionRegion);
    const ReferenceArguments references(graph, plan);
    std::vector<std::uint32_t> normal_incoming(count, 1);
    normal_incoming.front() = 0;
    test::Check(NestedPhaseSelections(graph, plan, {}, inputs.View(), normal_incoming, {}, {}, {}, references, {}).empty());
  }
}
void DenseNestedPathStorage() {
  for (const std::uint32_t count : {200U, 201U, 400U, 800U}) {
    ValueProgram graph;
    graph.blocks.resize(count + 1);
    graph.phases.resize(graph.blocks.size());
    const WorkBlockId join{count};
    constexpr ValueId parameter{0}, merged{1};
    graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
    graph.values.push_back({PhiDefinition{join}, ValueKinds::Language(), {}});
    EvaluationPlan plan{};
    plan.flow = EvaluationFlow::kPhased;
    plan.phis.emplace();
    // Every source block proves its own original edge path into the Phi.
    for (std::uint32_t i = 0; i < count; ++i) {
      graph.blocks[i] = {{}, 0, {i}, 1};
      graph.edges.push_back({{i}, join, FlowEdgeKind::kFallthrough, 0});
      graph.uses.emplace_back(merged, OperandRole::kPhiInput, ReadPurpose::kOperand,
          parameter, IncomingKey{EdgeId{i}});
      plan.phis->bundles.push_back({EdgeId{i}, 0, 1, {{{merged, ValueOperand{parameter}}}}, UseId{i}});
    }
    std::vector<std::uint32_t> incoming(graph.blocks.size());
    incoming.back() = count;
    // A dense path index needs at most two 32-bit identities and a tag per
    // block. The incoming edge supplies the tail without another coordinate.
    constexpr auto max_path_owner_bytes = 3 * sizeof(std::uint32_t);
    const auto limit = graph.blocks.size() * (max_path_owner_bytes + sizeof(WorkBlockId)) +
        graph.values.size() * (sizeof(std::optional<std::variant<OpId, ValueId>>) +
            2 * sizeof(std::optional<ValueId>) + sizeof(std::uint32_t) + 2 * sizeof(std::uint8_t));
    const ReferenceArguments references(graph, plan);
    const NestedInputs inputs(graph, plan);
    test::Check(NestedPhaseSelections(graph, plan, {}, inputs.View(), incoming, {}, {}, {}, references, {}).empty());
  }
}
void NestedPathOwnership() {
  constexpr WorkBlockId outer{0}, inner{1}, alternate{2}, left{3}, right{4}, join{5}, first{6};
  constexpr OpId outer_test{0}, inner_test{1}, outer_branch{2}, inner_branch{3}, right_producer{4};
  constexpr ValueId outer_condition{3}, inner_condition{4}, merged{5}, right_result{6};
  enum class ExtraEdge { kNone, kThrow, kEntry, kLoop, kPrefix };
  for (const std::uint32_t length : {1U, 200U, 201U}) {
    for (const auto& [extra, inline_right] : {
        std::pair{ExtraEdge::kPrefix, false}, std::pair{ExtraEdge::kNone, false}, std::pair{ExtraEdge::kThrow, false},
        std::pair{ExtraEdge::kEntry, false}, std::pair{ExtraEdge::kLoop, false},
        std::pair{ExtraEdge::kNone, true}, std::pair{ExtraEdge::kThrow, true}}) {
      ValueProgram graph;
      graph.blocks.resize(first.value + length);
      graph.phases.resize(graph.blocks.size());
      graph.phases[outer.value] = {{}, {}, ExceptionPhase::kCommit, outer_branch};
      graph.phases[inner.value] = {{}, {}, ExceptionPhase::kCommit, inner_branch};
      graph.ops.resize(inline_right ? 5 : 4);
      graph.ops[outer_branch.value].operation = ValueBranch{UnaryOperator::kToBoolean};
      graph.ops[outer_branch.value].first_use = UseId{0};
      graph.ops[outer_branch.value].use_count = 1;
      graph.ops[inner_branch.value].operation = ValueBranch{UnaryOperator::kToBoolean};
      graph.ops[inner_branch.value].first_use = UseId{1};
      graph.ops[inner_branch.value].use_count = 1;
      for (std::uint32_t parameter = 0; parameter < 3; ++parameter)
        graph.values.push_back({EntryDefinition{ParameterEntry{parameter}}, ValueKinds::Language(), {}});
      graph.values.push_back({OpResult{outer_test, outer}, ValueKinds::Language(), {}});
      graph.values.push_back({OpResult{inner_test, inner}, ValueKinds::Language(), {}});
      graph.values.push_back({PhiDefinition{join}, ValueKinds::Language(), {}});
      if (inline_right) {
        graph.ops[right_producer.value].operation = ValueString{};
        graph.ops[right_producer.value].block = right;
        graph.ops[right_producer.value].result = right_result;
        graph.blocks[right.value].first_op = right_producer;
        graph.blocks[right.value].op_count = 1;
        graph.values.push_back({OpResult{right_producer, right}, ValueKinds::Language(), {}});
      }
      graph.uses.emplace_back(outer_branch, OperandRole::kCondition, ReadPurpose::kOperand, outer_condition);
      graph.uses.emplace_back(inner_branch, OperandRole::kCondition, ReadPurpose::kOperand, inner_condition);
      EvaluationPlan plan{};
      plan.flow = EvaluationFlow::kPhased;
      plan.operations.resize(graph.ops.size());
      plan.phis.emplace();
      std::vector<std::uint32_t> normal_incoming(graph.blocks.size());
      const auto connect = [&](WorkBlockId from, WorkBlockId to,
                               FlowEdgeKind kind = FlowEdgeKind::kFallthrough) {
        auto& source = graph.blocks[from.value];
        const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
        if (!source.edge_count) source.first_edge = edge;
        graph.edges.push_back({from, to, kind, source.edge_count++});
        if (kind != FlowEdgeKind::kException) ++normal_incoming[to.value];
        return edge;
      };
      const auto leave = [&](WorkBlockId from, ValueId value) {
        const auto edge = connect(from, join);
        const UseId use{static_cast<std::uint32_t>(graph.uses.size())};
        graph.uses.emplace_back(merged, OperandRole::kPhiInput, ReadPurpose::kOperand, value, IncomingKey{edge});
        plan.phis->bundles.push_back({edge, 0, 1, {{{merged, ValueOperand{value}}}}, use});
        return edge;
      };
      connect(outer, first, FlowEdgeKind::kTaken);
      if (extra == ExtraEdge::kPrefix) {
        connect(outer, alternate);
        connect(alternate, inner);
        graph.blocks[alternate.value].first_op = inner_test;
        graph.blocks[alternate.value].op_count = 1;
        graph.ops[inner_test.value].operation = ValueString{};
        graph.ops[inner_test.value].result = inner_condition;
        graph.ops[inner_test.value].block = alternate;
        graph.values[inner_condition.value].origin = OpResult{inner_test, alternate};
        plan.operations[inner_test.value].kind = EvaluationKind::kRoot;
      } else {
        connect(outer, inner);
      }
      connect(inner, left, FlowEdgeKind::kTaken); connect(inner, right);
      if (extra == ExtraEdge::kThrow || extra == ExtraEdge::kEntry)
        connect(alternate, first, extra == ExtraEdge::kThrow ? FlowEdgeKind::kException : FlowEdgeKind::kFallthrough);
      const auto left_edge = leave(left, {0});
      const auto right_edge = leave(right, inline_right ? right_result : ValueId{1});
      if (inline_right) {
        plan.operations[right_producer.value].kind = EvaluationKind::kPhiInput;
        plan.operations[right_producer.value].consumer = plan.phis->bundles.back().expression_input;
      }
      const WorkBlockId last{first.value + length - 1};
      for (auto block = first.value; block < last.value; ++block) connect({block}, {block + 1});
      std::optional<EdgeId> final_edge;
      if (extra == ExtraEdge::kLoop) connect(last, first);
      else final_edge = leave(last, {2});
      const std::array roots{outer_test, inner_test, outer_branch, inner_branch, right_producer};
      const std::array<std::uint8_t, roots.size()> staged{};
      std::array<std::optional<OpId>, roots.size()> prefixes{};
      if (extra == ExtraEdge::kPrefix) prefixes[inner_test.value] = inner_branch;
      const ReferenceArguments references(graph, plan);
      const auto operations = graph.ops.size();
      NestedInputs inputs(graph, plan);
      bool fetched = false;
      const auto find = [&](std::vector<WorkBlockId> order) {
        fetched = false;
        const auto lookup = [&] {
          test::Check(!fetched);
          fetched = true;
          return std::span{prefixes}.first(operations);
        };
        return NestedPhaseSelections(graph, plan, {}, inputs.View(), normal_incoming,
          std::span{staged}.first(operations), std::span{roots}.first(operations),
          lookup, references, std::move(order));
      };
      const auto regions = find(inline_right ? PhaseSelectionPostorder(graph) : std::vector<WorkBlockId>{});
      test::Check(fetched == (extra == ExtraEdge::kPrefix));
      if (extra == ExtraEdge::kEntry || extra == ExtraEdge::kLoop) {
        test::Check(regions.empty());
        continue;
      }
      test::Check(regions.size() == 2 && regions[0].branch == inner_branch && regions[0].parent == outer_branch);
      test::Check(regions[0].keep_input == left_edge && regions[0].evaluate_input == right_edge);
      test::Check(regions[0].keep == left && regions[0].evaluate == right);
      test::Check(std::get<SelectionSnapshot>(*regions[0].consequent).value == ValueId{0});
      if (inline_right) test::Check(std::get<ValueId>(regions[0].right) == right_result);
      else test::Check(std::get<SelectionSnapshot>(regions[0].right).value == ValueId{1});
      test::Check(regions[1].branch == outer_branch && regions[1].complete_phi && regions[1].keep_input == final_edge);
      test::Check(regions[1].keep == last && regions[1].evaluate == inner);
      test::Check(std::get<SelectionSnapshot>(*regions[1].consequent).value == ValueId{2});
      test::Check(std::get<SelectionChild>(regions[1].right).branch == inner_branch);
      if (extra == ExtraEdge::kPrefix) {
        prefixes[inner_test.value].reset();
        test::Check(find({}).empty() && fetched);
        prefixes[inner_test.value] = inner_branch;
      }
      // Flat discovery may still have selected this wire from a larger copy
      // bundle. A nested leaf cannot inherit that broader admission rule.
      inputs.copies[final_edge->value] = 2;
      test::Check(find({}).empty());
    }
  }
}
void SavedLexicalReceiverCensus() {
  constexpr OpId load{0}, read{1}, call{2};
  constexpr ValueId base{0}, method{1};
  ValueProgram graph;
  graph.blocks = {{load, 1, {0}, 1}, {read, 1, {1}, 1}, {call, 1, {}, 0}};
  graph.edges = {{{0}, {1}, FlowEdgeKind::kFallthrough, 0}, {{1}, {2}, FlowEdgeKind::kFallthrough, 0}};
  graph.phases.resize(graph.blocks.size());
  graph.values = {{OpResult{load, {}}, ValueKinds::Language(), {}},
                  {OpResult{read, {}}, ValueKinds::Language(), {}}};
  graph.ops.resize(3);
  graph.ops[0].operation = ValueLexicalLoad{};
  graph.ops[0].result = base;
  graph.ops[1].operation = ValueNamedRead{};
  graph.ops[1].result = method;
  graph.ops[1].block = {1};
  graph.ops[1].use_count = 1;
  graph.ops[2].operation = ValueInvoke{InvokeReceiver::kExplicit, 0};
  graph.ops[2].block = {2};
  graph.ops[2].first_use = {1};
  graph.ops[2].use_count = 2;
  graph.uses.emplace_back(read, OperandRole::kBase, ReadPurpose::kOperand, base);
  graph.uses.emplace_back(call, OperandRole::kCallee, ReadPurpose::kOperand, method);
  graph.uses.emplace_back(call, OperandRole::kReceiver, ReadPurpose::kOperand, base);
  EvaluationPlan plan;
  plan.flow = EvaluationFlow::kPhased;
  plan.operations.resize(3);
  for (auto& op : plan.operations) op.kind = EvaluationKind::kRoot;
  const auto single = [&](ReceiverUses layout) {
    plan.receiver_uses = layout;
    std::size_t extent = 0;
    return PhaseCorridors(graph, plan, extent).SoleUse(base, UseId{0});
  };
  test::Check(single(ReceiverUses::kMemberReference));
  test::Check(!single(ReceiverUses::kRetainLexical));
  test::Check(!UsesExplicitReceiver(plan, call));  // Must still prove retained storage.
  graph.ops[0].operation = ValueGlobalRead{};
  test::Check(single(ReceiverUses::kRetainLexical));
  test::Check(!single(ReceiverUses::kExplicit));
}
void NestedPathReceiverReplay() {
  constexpr WorkBlockId outer{0}, inner{1}, fallback{2}, join{3};
  constexpr OpId outer_branch{0}, inner_branch{1}, property{2}, read{3}, invoke{4}, call{5};
  constexpr ValueId base{0}, first_test{1}, second_test{2}, merged{3},
      outer_member{4}, inner_member{5}, inner_result{6};
  constexpr auto language = ValueKinds::Language();
  ValueProgram graph;
  graph.blocks = {{{}, 0, {0}, 2}, {{}, 0, {2}, 2}, {{}, 0, {4}, 1}, {{}, 0, {}, 0}};
  graph.edges = {{outer, join, FlowEdgeKind::kTaken, 0}, {outer, inner, FlowEdgeKind::kFallthrough, 1},
      {inner, join, FlowEdgeKind::kTaken, 0}, {inner, fallback, FlowEdgeKind::kFallthrough, 1},
      {fallback, join, FlowEdgeKind::kFallthrough, 0}};
  graph.phases.resize(graph.blocks.size());
  graph.phases[outer.value] = {{}, {}, ExceptionPhase::kCommit, outer_branch};
  graph.phases[inner.value] = {{}, {}, ExceptionPhase::kCommit, inner_branch};
  graph.values = {{EntryDefinition{ParameterEntry{0}}, language, {}},
      {OpResult{outer_branch, outer}, language, {}}, {OpResult{inner_branch, inner}, language, {}},
      {PhiDefinition{join}, language, {}}, {OpResult{property, {}}, language, {}},
      {OpResult{read, {}}, language, {}}, {OpResult{invoke, {}}, language, {}}};
  graph.ops.resize(call.value + 1);
  const auto op = [&](OpId id, WorkBlockId block, std::uint32_t order, ValueOperation operation,
                      std::optional<ValueId> result = {}) {
    auto& node = graph.ops[id.value];
    node.block = block; node.order = order; node.operation = operation; node.result = result;
    node.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())};
  };
  const auto use = [&](OpId id, OperandRole role, ValueId value) {
    const UseId input{static_cast<std::uint32_t>(graph.uses.size())};
    auto& previous = graph.values[value.value].first_use;
    graph.uses.emplace_back(id, role, ReadPurpose::kOperand, value);
    graph.uses.back().next = previous;
    previous = input;
    ++graph.ops[id.value].use_count;
    return input;
  };
  op(outer_branch, outer, 0, ValueBranch{UnaryOperator::kToBoolean});
  use(outer_branch, OperandRole::kCondition, first_test);
  op(inner_branch, inner, 0, ValueBranch{UnaryOperator::kToBoolean});
  use(inner_branch, OperandRole::kCondition, second_test);
  op(property, join, 0, ValueNamedRead{}, outer_member);
  use(property, OperandRole::kBase, base);
  op(read, join, 1, ValueNamedRead{}, inner_member);
  use(read, OperandRole::kBase, merged);
  op(invoke, join, 2, ValueInvoke{InvokeReceiver::kExplicit, 0}, inner_result);
  const auto callee = use(invoke, OperandRole::kCallee, inner_member);
  use(invoke, OperandRole::kReceiver, merged);
  op(call, join, 3, ValueInvoke{InvokeReceiver::kExplicit, 1});
  const auto member = use(call, OperandRole::kCallee, outer_member);
  use(call, OperandRole::kReceiver, base);
  const auto argument = use(call, OperandRole::kArgument, inner_result);

  EvaluationPlan plan;
  plan.flow = EvaluationFlow::kPhased;
  plan.phase_prefix_domain = PhasePrefixDomain::kSelection;
  plan.operations.resize(graph.ops.size());
  plan.operations[read.value] = {EvaluationKind::kInline, callee, {}};
  plan.operations[invoke.value] = {EvaluationKind::kInline, argument, {}};
  plan.phis.emplace();
  for (const EdgeId edge : {EdgeId{0}, EdgeId{2}, EdgeId{4}}) {
    const UseId wire{static_cast<std::uint32_t>(graph.uses.size())};
    graph.uses.emplace_back(merged, OperandRole::kPhiInput, ReadPurpose::kOperand, base, IncomingKey{edge});
    plan.phis->bundles.push_back({edge, 0, 1, {{{merged, ValueOperand{base}}}}, wire});
  }
  const NestedInputs inputs(graph, plan);
  const std::array<std::uint32_t, 4> incoming{0, 1, 1, 3};
  const std::array roots{outer_branch, inner_branch, call, call, call, call};
  const std::array<std::uint8_t, roots.size()> staged{};
  const std::array<std::optional<OpId>, roots.size()> prefixes{};
  const auto find = [&] {
    const ReferenceArguments references(graph, plan, {}, ReferenceArgumentCalls::kAllMembers);
    return NestedPhaseSelections(graph, plan, {}, inputs.View(), incoming, staged, roots, [&] { return std::span{prefixes}; },
        references, {});
  };
  const auto check_family = [&](const std::vector<SelectionRegion>& regions) {
    test::Check(regions.size() == 2 && regions[0].branch == inner_branch && regions[0].parent == outer_branch);
    test::Check(regions[1].branch == outer_branch && regions[1].complete_phi);
  };
  plan.operations[property.value] = {EvaluationKind::kRoot, {}, TemporaryReason::kCrossRegionValue};
  check_family(find());
  plan.operations[property.value] = {EvaluationKind::kInline, member, {}};
  test::Check(find().empty());  // Inline calls do not seed unproved dual observations.
  plan.logical_values.resize(graph.values.size());
  plan.logical_values[merged.value] = outer_branch;
  check_family(find());
  plan.receiver_uses = ReceiverUses::kExplicit;
  test::Check(find().empty());  // An independently observed receiver cannot reuse the argument.
}
void SelectionMeets() {
  for (bool reverse : {false, true}) {
    std::uint64_t previous = 0;
    for (std::uint32_t count : {31U, 200U, 201U, 400U, 800U}) {
      std::vector<SelectionRegion> regions(count + 1);
      const auto id = [&](std::uint32_t i) { return OpId{reverse ? count - i : i}; };
      for (std::uint32_t i = 0; i <= count; ++i) {
        regions[i].branch = id(i);
        if (i && i < count) regions[i].parent = id((i - 1) / 2);
      }
      if (reverse) std::reverse(regions.begin(), regions.end());
      const auto check = [&]() {
        SelectionScopeMeet tree(count + 2, regions);
        for (std::uint32_t a = 0; a < count; ++a) {
          // Small independent ancestor-list oracle; production uses lifting.
          const auto b = count - a - 1;
          std::vector<std::uint32_t> ancestors;
          for (auto at = a;; at = (at - 1) / 2) {
            ancestors.push_back(at); if (!at) break;
          }
          auto expected = b;
          while (std::find(ancestors.begin(), ancestors.end(), expected) == ancestors.end())
            expected = (expected - 1) / 2;
          test::Check(tree.Meet(id(a), id(b)) == id(expected));
          test::Check(tree.Meet(id(b), id(a)) == id(expected));
          test::Check(!tree.Meet(id(a), id(count)));
          test::Check(!tree.Meet(id(a), OpId{count + 1}));
        }
      };
      check();
      check();

    }
  }
}
void SelectionScopeDomains() {
  {
    static_assert(sizeof(SelectionScopeClaim) == sizeof(OpId));
    constexpr OpId first{0}, second{1};
    SelectionScopeClaim claim;
    test::Check(!claim.Owner());
    claim.Include(first); claim.Include(first);
    test::Check(claim.Owner() == first);
    claim.Include(second); claim.Include(first);
    test::Check(!claim.Owner());
    claim.Assign(second); claim.Include(second);
    test::Check(claim.Owner() == second);
    bool refused = false;
    try { claim.Include(OpId{std::numeric_limits<std::uint32_t>::max()}); }
    catch (TreeStructureError error) { refused = error == TreeStructureError::kOwnership; }
    test::Check(refused && claim.Owner() == second);
  }
  {
    std::vector<SelectionRegion> view(2);view[0].branch={0};view[0].parent=OpId{2};
    view[1].branch={1};view[1].parent=OpId{0};
    const SelectionScopeTree tree(3,view);
    test::Check(!tree.Index().Find(OpId{2}));
    test::Check(tree.intervals[0].begin <= tree.intervals[1].begin && tree.intervals[1].begin < tree.intervals[0].end);
    view[1].branch = view[0].branch;
    bool duplicate = false;
    try { SelectionScopeIndex invalid(3, view); }
    catch (TreeStructureError error) { duplicate = error == TreeStructureError::kOwnership; }
    test::Check(duplicate);
  }
  for (bool reverse : {false,true}) {
    std::uint64_t previous=0;
    for (std::uint32_t count : {1U,200U,201U,400U,800U}) {
      std::vector<SelectionRegion> regions(count+1);
      const auto branch=[&](std::uint32_t i){return OpId{reverse?count-i:i};};
      for(std::uint32_t i=0;i<=count;++i) {
        regions[i].branch=branch(i);
        if(i && i<count)regions[i].parent=branch(i-1);
      }
      if(reverse)std::reverse(regions.begin(),regions.end());
      const SelectionScopeTree tree(count+1,regions);
      const auto interval=[&](std::uint32_t i){return tree.intervals[tree.Index().At(branch(i))];};

      const SelectionScopeTree repeated(count+1,regions);
      for (std::size_t i = 0; i < regions.size(); ++i) {
        const auto id = regions[i].branch;
        test::Check(tree.Index().Find(id) == i && repeated.Index().Find(id) == i);
      }
      test::Check(tree.intervals == repeated.intervals);
      const auto index_bytes = (count + 1) * sizeof(SelectionScopeOrdinal);
      const SelectionScopeTree borrowed(std::cref(tree.Index()));
      test::Check(&borrowed.Index() == &tree.Index() && tree.intervals == borrowed.intervals &&
          !borrowed.UsesProjectedParents());
      // The actual eager dependency graph may connect distinct phi families.
      // Its explicit parent view must preserve the same arena-independent
      // enclosure semantics; it does not mutate the discovered regions.
      auto independent = regions;
      std::vector<SelectionScopeParent> parents;
      for (auto& region : independent) { parents.push_back({region.parent}); region.parent.reset(); }
      const SelectionScopeTree projected(count+1, independent, parents);
      for (std::size_t i = 0; i < regions.size(); ++i)
        test::Check(projected.Index().Find(regions[i].branch) == i);
      test::Check(tree.intervals == projected.intervals);
      if (count > 1) {
        parents[tree.Index().At(branch(1))].completed_call = true;
        const SelectionScopeTree enclosed(std::cref(tree.Index()), parents);
        test::Check(enclosed.UsesProjectedParents());
        const auto& occurrence = enclosed.intervals[tree.Index().At(branch(count - 1))];
        const auto owner = interval(0).begin;
        const SelectionScopeRead phi = std::pair{ValueId{7}, EdgeId{8}};
        const std::array<SelectionScopeOwner, 2> reads{{
          {phi, std::nullopt, occurrence.begin}, {phi, occurrence.call_prefix, occurrence.begin}}};
        test::Check(occurrence.call_prefix == owner);
        std::vector<std::optional<UseId>> inputs(enclosed.intervals.size());
        inputs[occurrence.begin] = UseId{0};
        const SelectionScopeOwner reference{OpId{1}, owner, owner};
        test::Check(!reference.ArgumentInput(inputs));
        test::Check(reads[1].ArgumentInput(inputs) == UseId{0});
        inputs[owner] = UseId{2};
        test::Check(reference.ArgumentInput(inputs) == UseId{2});
        test::Check(SelectionOwns(reads, phi, interval(0)));
        test::Check(!SelectionOwns(reads, phi, occurrence));
        test::Check(!SelectionOwns(reads, phi, interval(count)));
        test::Check(!SelectionOwns(reads, std::pair{ValueId{6}, EdgeId{8}}, interval(0)));
        test::Check(!SelectionOwns(reads, std::pair{ValueId{7}, EdgeId{9}}, interval(0)));
        test::Check(!SelectionOwns(std::span(reads).first(1), phi, interval(0)));
      }
      parents[tree.Index().At(branch(0))].branch = branch(count - 1);
      bool bad_parent=false;
      try { SelectionScopeTree invalid(std::cref(tree.Index()), parents); }
      catch(TreeStructureError e){bad_parent=e==TreeStructureError::kOwnership;}
      test::Check(bad_parent);

      const std::array<SelectionScopeOwner, 2> owners{{
        {OpId{0}, interval(count - 1).begin, interval(count - 1).begin},
        {OpId{1}, interval(0).begin, interval(0).begin}}};
      test::Check(SelectionOwns(owners, OpId{0}, interval(0)));
      test::Check(SelectionOwns(owners, OpId{0}, interval(count - 1)));
      test::Check(!SelectionOwns(owners, OpId{0}, interval(count)));
      test::Check(!SelectionOwns(owners, OpId{2}, interval(0)));
      if (count > 1) test::Check(!SelectionOwns(owners, OpId{1}, interval(count - 1)));
      // A parent cycle is not a completed source execution domain.
      regions[tree.Index().At(branch(0))].parent=branch(count-1);
      bool refused=false;try{SelectionScopeTree invalid(count+1,regions);}
      catch(TreeStructureError e){refused=e==TreeStructureError::kOwnership;}test::Check(refused);
    }
  }
}
void PredicateAncestry() {
  enum class Boundary { kBranch, kPhiArm, kCycle, kRetained, kEffect, kThrow, kSnapshot };
  for (const auto flow : {EvaluationFlow::kNormal, EvaluationFlow::kPhased})
  for (const bool reverse : {false, true}) {
    std::uint64_t previous = 0;
    for (const std::uint32_t count : {200U, 201U, 400U, 800U}) {
      for (const auto boundary : {Boundary::kBranch, Boundary::kPhiArm, Boundary::kCycle, Boundary::kRetained,
                                  Boundary::kEffect, Boundary::kThrow, Boundary::kSnapshot}) {
        ValueProgram graph; EvaluationPlan plan;
        graph.ops.resize(count); graph.uses.resize(count); plan.operations.resize(count);
        plan.flow = flow;
        const auto id = [&](std::uint32_t ordinal) { return reverse ? count - 1 - ordinal : ordinal; };
        for (std::uint32_t i = 0; i < count; ++i) {
          const auto index = id(i);
          auto& op = graph.ops[index];
          op.operation = i % 2 ? ValueOperation{ValueBinary{BinaryOperator::kStrictEqual}} :
              ValueOperation{ValueUnary{UnaryOperator::kToBoolean}};
          op.normal = op.before_throw = LanguageEffect::kNone;
          op.exceptional = ExceptionalCompletion::kImpossible;
          graph.uses[index].owner = OpId{id((i + 1) % count)};
          graph.uses[index].role = OperandRole::kInput;
          plan.operations[index] = {EvaluationKind::kInline, UseId{index}, {}};
        }
        const auto terminal = id(count - 1);
        if (boundary == Boundary::kPhiArm) {
          graph.values.resize(1);
          graph.values[0].origin = PhiDefinition{{1}};
          graph.uses[terminal].owner = ValueId{0};
          graph.uses[terminal].role = OperandRole::kPhiInput;
          graph.uses[terminal].incoming = EdgeId{0};
          plan.operations[terminal] = {EvaluationKind::kPhiInput, UseId{terminal}, {}};
        } else if (boundary != Boundary::kCycle) {
          graph.ops[terminal].operation = ValueBranch{UnaryOperator::kToBoolean};
          plan.operations[terminal] = {EvaluationKind::kRoot, {}, {}};
        }
        const auto middle = id(count / 2);
        switch (boundary) {
          case Boundary::kBranch: case Boundary::kPhiArm: case Boundary::kCycle: break;
          case Boundary::kRetained:
            plan.operations[middle] = {EvaluationKind::kRoot, {}, {}};
            graph.ops[middle].operation = ValueCopy{};
            graph.ops[middle].result = ValueId{0}; graph.ops[middle].use_count = 1;
            graph.values.resize(1); graph.values[0].first_use = UseId{middle};
            break;
          case Boundary::kEffect: graph.ops[middle].before_throw = LanguageEffect::kHeapRead; break;
          case Boundary::kThrow: graph.ops[middle].exceptional = ExceptionalCompletion::kMayThrow; break;
          case Boundary::kSnapshot: plan.operations[middle].kind = EvaluationKind::kPredicateSnapshot; break;
        }
        const auto roots = IndexSelectionRoots(graph, plan);
        for (std::uint32_t i = 0; i < count; ++i) {
          const bool owned = boundary != Boundary::kCycle && boundary != Boundary::kPhiArm &&
              (boundary == Boundary::kBranch || i > count / 2);
          test::Check(roots[id(i)] == (owned ? std::optional{OpId{terminal}} : std::nullopt));
        }
        const auto candidates = IndexSelectionRoots(graph, plan,
            PredicateCopies::kRetained, SelectionRoots::kCandidateExpression);
        for (std::uint32_t i = 0; i < count; ++i) {
          const bool owned = boundary != Boundary::kCycle &&
              (boundary != Boundary::kRetained || i > count / 2);
          test::Check(candidates[id(i)] == (owned ? std::optional{OpId{terminal}} : std::nullopt));
        }
        test::Check(IndexSelectionRoots(graph, plan,
            PredicateCopies::kRetained, SelectionRoots::kCandidateExpression) == candidates);
        const auto transparent = IndexSelectionRoots(graph, plan, PredicateCopies::kTransparent);
        if (boundary == Boundary::kRetained) {
          for (const auto root : transparent) test::Check(root == OpId{terminal});
          graph.uses[middle].next = UseId{static_cast<std::uint32_t>(graph.uses.size())};
          graph.uses.push_back(graph.uses[middle]); graph.uses.back().next.reset();
          test::Check(IndexSelectionRoots(graph, plan, PredicateCopies::kTransparent) == roots);
          graph.uses.pop_back(); graph.uses[middle].next.reset();
        } else test::Check(transparent == roots);
        test::Check(IndexSelectionRoots(graph, plan) == roots);
        if (boundary == Boundary::kBranch) {

        }
      }
    }
  }
}
void StageCounts() {
  enum class Route { kOnce, kRepeatAll, kRepeatExpression, kThrow, kSkip, kCycle };
  for (const auto route : {Route::kOnce, Route::kRepeatAll, Route::kRepeatExpression,
                           Route::kThrow, Route::kSkip, Route::kCycle}) {
    std::uint64_t previous = 0;
    for (std::uint32_t count : {2U, 200U, 201U, 400U, 800U}) {
      RecoveryFlow flow; flow.events.resize(count * 2 + 3);
      flow.entry = {0}; flow.terminal = {count * 2 + 2};
      const FlowPoint expression{count * 2 + 1};
      const auto edge = [&](FlowPoint from, FlowPoint to, FlowCompletion completion = FlowCompletion::kNormal) {
        const auto id = flow.edges.size();
        flow.edges.push_back({from, to, completion, flow.events[to.value].incoming, flow.events[from.value].outgoing});
        flow.events[to.value].incoming = flow.events[from.value].outgoing = id;
      };
      for (std::uint32_t i = 0; i < flow.terminal.value; ++i) edge({i}, {i + 1});
      for (std::uint32_t i = 0; i < count; ++i)
        flow.stage_boundaries.push_back({{i * 2 + 1}, {0}, FlowStageBoundaryKind::kStage});
      flow.stage_boundaries.push_back({expression, {0}, FlowStageBoundaryKind::kExpression});
      switch (route) {
        case Route::kOnce: break;
        case Route::kRepeatAll: edge(expression, {1}); break;
        case Route::kRepeatExpression: edge(expression, expression); break;
        case Route::kThrow: edge({2}, flow.terminal, FlowCompletion::kThrow); break;
        case Route::kSkip: edge({0}, expression); break;
        case Route::kCycle: edge({2}, {2}); break;
      }
      const bool accepted = ExceptionStageCountsMatch(flow);
      test::Check(accepted == (route == Route::kOnce || route == Route::kRepeatAll));
      if (route == Route::kThrow && count == 2) {
        // A trial may decline a real bypass. A conflicting boundary table
        // must still report an ownership error before inspecting the routes.
        flow.stage_boundaries.push_back(flow.stage_boundaries.front());
        bool rejected = false;
        try { (void)ExceptionStageCountsMatch(flow); }
        catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
        test::Check(rejected);
      }
      if (!accepted) continue;

      test::Check(ExceptionStageCountsMatch(flow));
    }
  }
}
void StageCountsOnExecutablePaths() {
  enum class Reach { kNeither, kFirst, kSecond };
  for (const bool result_stage : {false, true}) {
    for (const auto reach : {Reach::kNeither, Reach::kFirst, Reach::kSecond}) {
      RecoveryFlow flow;
      flow.events.resize(6);
      flow.entry = {0};
      flow.terminal = {5};
      const auto edge = [&](FlowPoint from, FlowPoint to, FlowCompletion completion) {
        const auto id = flow.edges.size();
        flow.edges.push_back({from, to, completion, flow.events[to.value].incoming, flow.events[from.value].outgoing});
        flow.events[to.value].incoming = flow.events[from.value].outgoing = id;
      };
      edge({0}, {1}, FlowCompletion::kNormal);
      edge({1}, {2}, FlowCompletion::kNormal);
      edge({2}, {5}, FlowCompletion::kNormal);
      edge({3}, {5}, FlowCompletion::kThrow);
      edge({4}, {5}, FlowCompletion::kNormal);
      edge({4}, {4}, FlowCompletion::kNormal);
      if (reach == Reach::kFirst) edge({0}, {3}, FlowCompletion::kNormal);
      if (reach == Reach::kSecond) edge({0}, {4}, FlowCompletion::kNormal);
      if (result_stage) {
        flow.result_stage_boundaries = {{{1}, {1}, true, false}, {{2}, {1}, false, true},
                                        {{3}, {3}, true, false}, {{4}, {3}, false, true}};
      } else {
        using Kind = FlowStageBoundaryKind;
        flow.stage_boundaries = {{{1}, {0}, Kind::kStage}, {{2}, {0}, Kind::kExpression},
                                 {{3}, {1}, Kind::kStage}, {{4}, {1}, Kind::kExpression}};
      }
      test::Check(ExceptionStageCountsMatch(flow) == (reach == Reach::kNeither));
      if (result_stage && reach == Reach::kFirst) {
        flow.result_stage_boundaries.front().point = flow.terminal;
        bool rejected = false;
        try { (void)ExceptionStageCountsMatch(flow); }
        catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
        test::Check(rejected);
      }
    }
  }
}
void BoundaryCounts() {
  for (const bool repeated_stage : {false, true}) {
    RecoveryFlow flow; flow.events.resize(5); flow.entry = {0}; flow.terminal = {4};
    const auto edge = [&](FlowPoint from, FlowPoint to) {
      const auto id = flow.edges.size();
      flow.edges.push_back({from, to, FlowCompletion::kNormal,
          flow.events[to.value].incoming, flow.events[from.value].outgoing});
      flow.events[to.value].incoming = flow.events[from.value].outgoing = id;
    };
    edge({0}, {1}); edge({1}, {2}); edge({2}, {3});
    edge({3}, repeated_stage ? FlowPoint{1} : FlowPoint{2}); edge({3}, {4});
    const std::array<FlowPoint, 2> boundaries{{{1}, {2}}};
    const auto motion = std::get<FlowMotion>(AnalyzeFlowBoundaryMotion(flow, boundaries));
    test::Check(motion.next[1] == FlowPoint{2});
    // A one-time stage still dominates a loop's repeated expression. Only
    // the universal previous boundary proves one stage per evaluation.
    test::Check((motion.previous[2] == FlowPoint{1}) == repeated_stage);
  }
}
// Returns the planner's work, for linear-scaling checks.
std::uint64_t Run(abc::ProfileId profile, Variant variant, std::uint32_t chain = 0, bool early_pure = false) {
  const bool later_eager = variant == Variant::kLaterEager || variant == Variant::kLaterEagerCopy ||
      variant == Variant::kLaterEagerSplit || variant == Variant::kLaterEagerForeign;
  const bool direct_eager = variant == Variant::kDirectEager || variant == Variant::kDirectEagerCopy ||
      variant == Variant::kDirectEagerSplit || variant == Variant::kDirectEagerForeign ||
      variant == Variant::kDirectEagerOutsideTry;
  const bool span = variant == Variant::kMixedSpan || variant == Variant::kMixedSpanCopies || variant == Variant::kMixedSpanSplit;
  const bool mixed = span || variant == Variant::kMixedCondition || variant == Variant::kMixedCopies ||
      variant == Variant::kMixedSplit || variant == Variant::kMixedForeign || variant == Variant::kMixedEscape;
  const bool conditional = mixed || variant == Variant::kCondition || variant == Variant::kConditionCopies ||
      variant == Variant::kConditionForeign || variant == Variant::kConditionEscape;
  const bool forwarded_arm = variant == Variant::kForwardedArm || variant == Variant::kForwardedArmCopies ||
      variant == Variant::kForwardedArmEffect;
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kCallee = 0, kLeft = 1, kArgument = 2, kResult = 3;
  constexpr std::uint8_t kSnapshot = 4;
  constexpr std::uint8_t kObject = 8, kCondition = 9, kX = 10, kY = 11;
  // Prelude outside the try: the handler may read kLeft on every path.
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDAI_IMM32), 0, 0, 0, 0, op(abc::Opcode::kSTA_V8), kLeft};
  if (variant == Variant::kConditionEscape || variant == Variant::kMixedEscape)
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSnapshot});
  if (early_pure) bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCondition,
      op(abc::Opcode::kISTRUE), op(abc::Opcode::kSTA_V8), kSnapshot});
  const auto try_begin = static_cast<std::uint32_t>(bytes.size());
  if (variant == Variant::kUniformCopies) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kObject,
        op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    if (!early_pure) bytes.insert(bytes.end(), {op(abc::Opcode::kLDAI_IMM32), 1, 0, 0, 0});
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kLeft});
  }
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kObject,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kSTA_V8), kCallee});
  if (variant != Variant::kUniformCopies)
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDAI_IMM32), 1, 0, 0, 0, op(abc::Opcode::kSTA_V8), kLeft});
  // A getter whose result is discarded: an ordered event outside the call tree.
  const auto foreign = [&] {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kObject, op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
  };
  if (variant == Variant::kForeignBefore) foreign();
  const bool selection_input = variant == Variant::kSelectionInput || variant == Variant::kSelectionCopy ||
      variant == Variant::kSelectionForeign || variant == Variant::kSelectionEscape ||
      variant == Variant::kSelectionValue;
  if (selection_input) {
    foreign();
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSnapshot});
    if (variant == Variant::kSelectionCopy)
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSnapshot, op(abc::Opcode::kSTA_V8), kArgument,
          op(abc::Opcode::kLDA_V8), kArgument, op(abc::Opcode::kSTA_V8), kSnapshot});
    if (variant == Variant::kSelectionForeign) foreign();
  }
  constexpr auto kIsFalse = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8);
  constexpr unsigned kByteBits = 8;
  if (forwarded_arm) {
    // receiver.f(1, enabled ? (value?.f || 0) : 0). Save the optional
    // result before testing it, then forward it through the kept arm.
    const auto jump = [&](abc::Opcode opcode) {
      const auto pc = bytes.size();
      bytes.insert(bytes.end(), {op(opcode), 0, 0, 0, 0});
      return pc;
    };
    const auto bind = [&](std::size_t pc, std::size_t target) {
      const auto distance = static_cast<std::uint32_t>(target - pc);
      for (unsigned b = 0; b < sizeof(distance); ++b) bytes[pc + 1 + b] = static_cast<std::uint8_t>(distance >> (b * kByteBits));
    };
    const auto predicate = [&](std::uint16_t opcode) {
      bytes.insert(bytes.end(), {static_cast<std::uint8_t>(opcode), static_cast<std::uint8_t>(opcode >> kByteBits), 0});
      return jump(abc::Opcode::kJNEZ_IMM32);
    };
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCondition});
    const auto disabled = predicate(kIsFalse);
    const auto missing = [&](abc::Opcode constant) {
      bytes.insert(bytes.end(), {op(constant), op(abc::Opcode::kSTRICTEQ_IMM8_V8), 0, kX});
      return jump(abc::Opcode::kJNEZ_IMM32);
    };
    const auto undefined = missing(abc::Opcode::kLDUNDEFINED);
    const auto null = missing(abc::Opcode::kLDNULL);
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kX, op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    const auto present = jump(abc::Opcode::kJMP_IMM32);
    bind(undefined, bytes.size()); bind(null, bytes.size());
    bytes.push_back(op(abc::Opcode::kLDUNDEFINED));
    bind(present, bytes.size());
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSnapshot});
    if (variant == Variant::kForwardedArmEffect) bytes.push_back(op(abc::Opcode::kDEBUGGER));
    const auto truthy = predicate(static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_ISTRUE_PREF_IMM8));
    const auto zero = [&] { bytes.insert(bytes.end(), {op(abc::Opcode::kLDAI_IMM32), 0, 0, 0, 0}); };
    zero();
    const auto replaced = jump(abc::Opcode::kJMP_IMM32);
    bind(truthy, bytes.size());
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSnapshot});
    if (variant == Variant::kForwardedArmCopies)
      for (std::uint32_t i = 0; i < chain; ++i)
        bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument, op(abc::Opcode::kLDA_V8), kArgument});
    bind(replaced, bytes.size());
    const auto selected = jump(abc::Opcode::kJMP_IMM32);
    bind(disabled, bytes.size()); zero(); bind(selected, bytes.size());
  } else if (conditional) {
    std::vector<std::size_t> branches;
    const auto test = [&] {
      bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kIsFalse), static_cast<std::uint8_t>(kIsFalse >> kByteBits), 0});
      branches.push_back(bytes.size()); bytes.insert(bytes.end(), {op(abc::Opcode::kJNEZ_IMM32), 0, 0, 0, 0});
    };
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCondition}); test();
    if (mixed) {
      // Independent inner phi: x && (getter || getter), then the outer arms.
      // Copies change transport length without changing the two phi identities.
      foreign(); bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSnapshot,
          static_cast<std::uint8_t>(kIsFalse), static_cast<std::uint8_t>(kIsFalse >> kByteBits), 0});
      const auto evaluate = bytes.size(); bytes.insert(bytes.end(), {op(abc::Opcode::kJNEZ_IMM32), 0, 0, 0, 0});
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSnapshot});
      const auto join = bytes.size(); bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM32), 0, 0, 0, 0});
      const auto rhs = bytes.size(); foreign();
      const auto end = bytes.size();
      for (const auto [branch, target] : {std::pair{evaluate, rhs}, std::pair{join, end}}) {
        const auto distance = static_cast<std::uint32_t>(target - branch);
        for (unsigned b = 0; b < sizeof(distance); ++b) bytes[branch + 1 + b] = static_cast<std::uint8_t>(distance >> (b * kByteBits));
      }
      if (variant == Variant::kMixedCopies || variant == Variant::kMixedSpanCopies)
        for (std::uint32_t i = 0; i < chain; ++i)
          bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument, op(abc::Opcode::kLDA_V8), kArgument});
      if (variant == Variant::kMixedSplit || variant == Variant::kMixedSpanSplit)
        for (std::uint32_t i = 0; i < chain; ++i)
          bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
      if (variant == Variant::kMixedForeign) bytes.push_back(op(abc::Opcode::kDEBUGGER));
      test();
    } else for (std::uint32_t i = 0; i < std::max(1U, chain); ++i) {
      foreign();
      if (variant == Variant::kConditionCopies || variant == Variant::kConditionEscape) {
        bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSnapshot, op(abc::Opcode::kLDA_V8), kSnapshot});
      }
      if (variant == Variant::kConditionForeign) bytes.push_back(op(abc::Opcode::kDEBUGGER));
      test();
    }
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kX, op(abc::Opcode::kJMP_IMM8), 4});
    const auto shared = bytes.size();
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kY});
    for (const auto branch : branches) {
      const auto distance = static_cast<std::uint32_t>(shared - branch);
      for (unsigned b = 0; b < sizeof(distance); ++b) bytes[branch + 1 + b] = static_cast<std::uint8_t>(distance >> (b * kByteBits));
    }
  } else {
    const auto branch = variant == Variant::kDirectEagerSplit ? std::uint8_t{8} : std::uint8_t{6};
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), (selection_input || early_pure) ? kSnapshot : kCondition,
        static_cast<std::uint8_t>(kIsFalse), static_cast<std::uint8_t>(kIsFalse >> kByteBits), 0,
        op(abc::Opcode::kJNEZ_IMM8), branch, op(abc::Opcode::kLDA_V8), selection_input ? kSnapshot : kX});
    if (variant == Variant::kDirectEagerSplit) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
    bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 4, op(abc::Opcode::kLDA_V8), kY});
  }
  if (variant == Variant::kForeignAfterJoin) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument});
    foreign();
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kArgument});
  }
  if ((!conditional && !later_eager && !forwarded_arm) || span) bytes.insert(bytes.end(), {op(abc::Opcode::kADD2_IMM8_V8), 0, kLeft});
  for (std::uint32_t i = 0; variant == Variant::kChain && i < chain; ++i) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument});
    foreign();
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kArgument, op(abc::Opcode::kADD2_IMM8_V8), 0, kLeft});
  }
  if (variant == Variant::kPureChain || variant == Variant::kUniformCopies || variant == Variant::kSelectionInput ||
      variant == Variant::kSelectionValue)
    for (std::uint32_t i = 0; i < chain; ++i) bytes.insert(bytes.end(), {op(abc::Opcode::kTYPEOF_IMM8), 0});
  bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument});
  if (variant == Variant::kDirectEagerCopy)
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kArgument, op(abc::Opcode::kSTA_V8), kArgument});
  if (variant == Variant::kDirectEagerForeign) foreign();
  if (later_eager) {
    foreign();
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSnapshot});
    if (variant == Variant::kLaterEagerCopy)
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSnapshot, op(abc::Opcode::kSTA_V8), kLeft});
    if (variant == Variant::kLaterEagerSplit) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
    if (variant == Variant::kLaterEagerForeign) foreign();
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDTRUE), op(abc::Opcode::kSTRICTEQ_IMM8_V8), 0,
        variant == Variant::kLaterEagerCopy ? kLeft : kSnapshot, op(abc::Opcode::kSTA_V8), kLeft});
  }
  const auto before_call = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee});
  if (variant == Variant::kSelectionValue)
    bytes.insert(bytes.end(), {op(abc::Opcode::kCALLARG1_IMM8_V8), 0, kArgument});
  else if (later_eager)
    bytes.insert(bytes.end(), {op(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, kObject, kArgument, kLeft});
  else if (forwarded_arm)
    bytes.insert(bytes.end(), {op(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, kObject, kLeft, kArgument});
  else bytes.insert(bytes.end(), {op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, kObject, kArgument});
  bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kResult});
  if (variant == Variant::kExtraUse)
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee, op(abc::Opcode::kSTA_V8), kResult});
  if (variant == Variant::kSelectionEscape || variant == Variant::kConditionEscape || variant == Variant::kMixedEscape)
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSnapshot, op(abc::Opcode::kSTA_V8), kResult});
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kResult, op(abc::Opcode::kRETURN)});
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  // Reading a register assigned inside the span gives its throw points catch copies.
  if ((variant == Variant::kCatchCopies || variant == Variant::kUniformCopies)) bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kLeft});
  bytes.push_back(op(abc::Opcode::kRETURN));
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {try_begin}; region.length = handler_pc - try_begin; region.handler_count = 1;
  if (variant == Variant::kCallOutsideTry || variant == Variant::kDirectEagerOutsideTry)
    region.length = before_call - try_begin;
  abc::CatchHandler handler; handler.offset = {handler_pc};
  handler.length = (variant == Variant::kCatchCopies || variant == Variant::kUniformCopies) ? 3 : 1;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 7, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage, {}, {}, CallResultValues::kLanguage,
      FrameReceiver::kUnknown, ArithmeticSemantics::kSourceNumeric));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  std::optional<OpId> callee, call;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!callee && std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) callee = OpId{static_cast<std::uint32_t>(i)};
    if (std::holds_alternative<ValueInvoke>(graph.ops[i].operation)) call = OpId{static_cast<std::uint32_t>(i)};
  }
  test::Check(callee && call);
  if (direct_eager) {
    // Isolate the initial selection pass. The ordinary composer can also
    // recover the simplest graph, masking a missing direct argument owner
    // here. Build the checked statement schedule before proposing inlining.
    auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, IncomingCells::kReject,
        {}, {}, {}, {}, ClosureWrites::kUnknown, {}, {}, nullptr, nullptr, {}, {}, {}, {},
        PhaseSelectionPlacement::kStatements));
    test::Check(!MemberReferenceInline(graph, plan, *call, *callee));
    plan.phase_selection_placement = PhaseSelectionPlacement::kExpression;
    plan.phase_prefix_domain = PhasePrefixDomain::kSelection;
    plan.eager_references = {*call};
    bool guarded = false;
    test::Check(std::holds_alternative<InitialPhaseSelections>(BuildPhaseSelectionOperands(graph, plan, guarded)));
    const bool placed = MemberReferenceInline(graph, plan, *call, *callee);
    test::Check(placed == (variant != Variant::kDirectEagerForeign && variant != Variant::kDirectEagerOutsideTry));
    const PhaseCallReference reference{*callee, *call};
    test::Check(std::ranges::any_of(plan.phase_selections, [&](const auto& selected) {
      return selected.execution == *call &&
          std::ranges::find(selected.ancestors, reference) != selected.ancestors.end();
    }) == placed);
    return graph.ops.size() + graph.edges.size();
  }
  auto built = BuildPhasedEvaluationPlan(graph, IncomingCells::kReject);
  test::Check(std::holds_alternative<EvaluationPlan>(built));
  const auto evaluation = std::get<EvaluationPlan>(std::move(built));
  // Most operations never refuse a call route. A successful evaluation plan
  // should only retain diagnostic rows for the actual refusals.
  test::Check(evaluation.call_route_refusals.size() < graph.ops.size());
  for (std::size_t i = 1; i < evaluation.call_route_refusals.size(); ++i)
    test::Check(evaluation.call_route_refusals[i - 1].call < evaluation.call_route_refusals[i].call);
  if (forwarded_arm) {
    const bool accepted = variant != Variant::kForwardedArmEffect;
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, evaluation)) == accepted);
    if (accepted) {
      const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
      const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
      const ExceptionTreeInput context{body, input, regions, control};
      std::vector<ExpressionConstant> constants(graph.ops.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i)
        if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
      FunctionSyntax syntax{};
      syntax.callable = CallableKind::kFunction;
      syntax.strictness = Strictness::kStrict;
      syntax.names = {u"field"};
      syntax.parameters.resize(frame.parameters);
      const auto draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
          graph, context, evaluation, syntax, {constants, 1}));
      test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(
          graph, context, evaluation, draft.tree, {constants, 1})));
    }
    return graph.ops.size() + graph.edges.size();
  }
  if (later_eager) {
    const bool accepted = variant != Variant::kLaterEagerForeign;
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, evaluation)) == accepted);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
    if (accepted) {
      const auto read = std::find_if(graph.ops.begin() + callee->value + 1, graph.ops.end(),
          [](const ValueOp& op) { return std::holds_alternative<ValueNamedRead>(op.operation); });
      test::Check(read != graph.ops.end());
      const auto id = static_cast<std::size_t>(read - graph.ops.begin());
      const auto input = evaluation.operations[id].consumer;
      test::Check(evaluation.operations[id].kind == EvaluationKind::kInline && input.has_value());
      const auto& use = graph.uses[input->value];
      const auto compare = std::get<OpId>(use.owner);
      test::Check(std::holds_alternative<ValueBinary>(graph.ops[compare.value].operation));
      test::Check(use.role == OperandRole::kLeft);
      // The call input fixes the argument's order, but cannot consume the
      // property itself. Its comparison owns the only original read.
      auto forged = evaluation;
      forged.operations[id].consumer = evaluation.operations[compare.value].consumer;
      if (!forged.phase_references.empty() && forged.phase_references[id])
        forged.phase_references[id] = forged.operations[id].consumer;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    }
    return graph.ops.size() + graph.edges.size();
  }
  if (variant == Variant::kMixedEscape || variant == Variant::kForeignAfterJoin) {
    const auto gate = variant == Variant::kMixedEscape ? CallRouteGate::kScope : CallRouteGate::kLaterEvent;
    test::Check(std::ranges::count_if(evaluation.call_route_refusals, [&](const CallRouteNote& note) {
      return note.refusal.gate == gate && note.refusal.at && note.refusal.at_kind;
    }) == 1);
  }
  if (conditional) {
    const bool accepted = span || variant == Variant::kCondition || variant == Variant::kConditionCopies ||
        variant == Variant::kMixedCondition || variant == Variant::kMixedCopies || variant == Variant::kMixedSplit;
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, evaluation)) == accepted);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
    if (mixed) {
      if (accepted) {
        test::Check(evaluation.phase_selections.size() == 2);
        test::Check(evaluation.phase_selections[0].value != evaluation.phase_selections[1].value);
        test::Check(evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection);
        auto forged = evaluation;
        forged.phase_selections.pop_back();
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
        forged = evaluation;
        forged.phase_selections.back().execution = forged.phase_selections.back().branch;
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
        if (chain == 1) {
          const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
          const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
          const ExceptionTreeInput context{body, input, regions, control};
          std::vector<ExpressionConstant> constants(graph.ops.size());
          for (std::size_t i = 0; i < graph.ops.size(); ++i)
            if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
          FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
          syntax.strictness = Strictness::kStrict; syntax.names = {u"field"};
          syntax.parameters.resize(frame.parameters);
          const auto draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
              graph, context, evaluation, syntax, {constants, 1}));
          test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(
              graph, context, evaluation, draft.tree, {constants, 1})));
          auto tree = draft.tree;
          bool changed = false;
          for (auto& node : tree.expressions) if (auto* logical = std::get_if<LogicalExpr>(&node.expression)) {
            std::swap(logical->left, logical->right); changed = true; break;
          }
          test::Check(changed && std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(
              graph, context, evaluation, tree)));
        }
      }
      return graph.ops.size() + graph.edges.size();
    }
    if (accepted) {
      test::Check(evaluation.phase_selections.size() == 1);
      const auto& selection = evaluation.phase_selections.front();
      test::Check(selection.condition_prefixes.size() == std::max(1U, chain));
      auto forged = evaluation;
      const auto prefix = selection.condition_prefixes.front();
      forged.phase_selections.front().condition_prefixes.front().branch = selection.branch;
      forged.phase_prefixes[prefix.operation.value] = selection.branch;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
      forged = evaluation;
      forged.phase_selections.front().condition_prefixes.erase(forged.phase_selections.front().condition_prefixes.begin());
      forged.phase_prefixes[prefix.operation.value].reset();
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
      if (chain == 1) {
        const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
        const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
        const ExceptionTreeInput context{body, input, regions, control};
        std::vector<ExpressionConstant> constants(graph.ops.size());
        for (std::size_t i = 0; i < graph.ops.size(); ++i)
          if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
        FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
        syntax.strictness = Strictness::kStrict; syntax.names = {u"field"};
        syntax.parameters.resize(frame.parameters);
        const auto draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
            graph, context, evaluation, syntax, {constants, 1}));
        test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(
            graph, context, evaluation, draft.tree, {constants, 1})));
        auto tree = draft.tree;
        bool moved = false;
        for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
          const auto* logical = std::get_if<LogicalExpr>(&tree.expressions[i].expression);
          if (!logical) continue;
          const auto right = logical->right;
          const auto* sequence = std::get_if<SequenceExpr>(&tree.expressions[right.value].expression);
          if (!sequence || tree.expressions[right.value].origin.value != graph.ops[prefix.branch.value].origin.value) continue;
          const auto old_logical = *logical; const auto old_sequence = *sequence;
          // Same nodes and occurrences: move only the RHS getter before the
          // short circuit. Independent flow must reject its new execution domain.
          tree.expressions[right.value] = {LogicalExpr{old_logical.operation, old_logical.left, old_sequence.right}, tree.expressions[i].origin};
          tree.expressions[i].expression = SequenceExpr{old_sequence.left, right};
          moved = true; break;
        }
        test::Check(moved && std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(
            graph, context, evaluation, tree)));
      }
    }
    return graph.ops.size() + graph.edges.size();
  }
  if (variant == Variant::kUniformCopies) callee = MemberProperty(graph, evaluation, *call);
  test::Check(callee.has_value());
  if (variant == Variant::kForeignBefore || variant == Variant::kSelectionForeign) {
    std::optional<OpId> comma;
    for (auto i = callee->value + 1; i < call->value; ++i)
      if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) comma = OpId{i};
    test::Check(comma.has_value());
    const PhaseCallReference reference{*callee, *call};
    test::Check(evaluation.RequestsEagerReference(*call) && MemberReferenceInline(graph, evaluation, *call, *callee));
    test::Check(std::ranges::any_of(evaluation.phase_selections, [&](const auto& selected) {
      return std::ranges::find(selected.prefix, *comma) != selected.prefix.end() &&
          std::ranges::find(selected.ancestors, reference) != selected.ancestors.end();
    }));
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, evaluation)));
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
    return graph.ops.size() + graph.edges.size();
  }
  const bool composed = variant == Variant::kBase || variant == Variant::kPureChain ||
      variant == Variant::kSelectionInput || variant == Variant::kSelectionCopy || variant == Variant::kUniformCopies;
  const bool stable = variant == Variant::kSelectionValue;
  if (stable) test::Check(evaluation.phase_selections[0].prefix.empty());
  if (variant == Variant::kBase || variant == Variant::kPureChain)
    test::Check(evaluation.phase_prefix_domain == PhasePrefixDomain::kPredicate);
  // A foreign event after the join, or catch staging of a span event, may
  // already keep the selection itself uncommitted; nothing is crossed then.
  test::Check(!evaluation.phase_selections.empty() || variant == Variant::kForeignAfterJoin ||
      variant == Variant::kCatchCopies || variant == Variant::kSelectionForeign);
  test::Check(evaluation.phase_compositions.empty() != composed);
  const bool saved = variant == Variant::kCatchCopies || variant == Variant::kSelectionEscape;
  const bool retained_result = variant == Variant::kExtraUse;
  test::Check(bool(evaluation.result_saved) == (saved || retained_result));
  test::Check((evaluation.operations[callee->value].kind == EvaluationKind::kInline) == (composed || saved));
  test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, evaluation)) == (composed || stable || saved));
  const auto checked = std::get<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation));
  if (variant == Variant::kBase) {
    VerifyPhaseSelectionOperands(graph, evaluation);
    const auto forest = std::get<PhaseEvaluationCost>(VerifyPhaseExpressionForest(graph, evaluation));
    const auto independent = std::get<PhaseEvaluationCost>(VerifyPhaseExpressions(graph, evaluation));
    auto stale = evaluation;
    stale.phase_children.clear();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhaseExpressions(graph, stale)));
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, stale)));
    stale = evaluation;
    auto& occurrence = stale.phase_selections.front().input;
    test::Check(occurrence.has_value() && graph.uses.size() > 1);
    occurrence = UseId{static_cast<std::uint32_t>((occurrence->value + 1) % graph.uses.size())};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhaseExpressions(graph, stale)));
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, stale)));
  }
  const auto rejected = [&](const EvaluationPlan& forged) {
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
  };
  if (retained_result || variant == Variant::kSelectionEscape) {
    auto stripped = evaluation;
    stripped.result_saved.reset();
    rejected(stripped);
  }
  if (stable) {
    test::Check(!NeedsMemberReference(graph, evaluation, *call));
    test::Check(evaluation.phase_prefix_domain == PhasePrefixDomain::kPredicate);
    auto forged = evaluation;
    forged.phase_prefix_domain = PhasePrefixDomain::kSelection;
    rejected(forged);  // An expanded certificate cannot borrow legacy prefixes.
    return graph.ops.size() + graph.edges.size();
  }
  test::Check(NeedsMemberReference(graph, evaluation, *call));
  auto protocol = evaluation;
  protocol.operations[call->value].kind = EvaluationKind::kForOfEvent;
  test::Check(!NeedsMemberReference(graph, protocol, *call));
  if (variant == Variant::kSelectionEscape) return graph.ops.size() + graph.edges.size();
  if (saved) {
    const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
    const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
    const ExceptionTreeInput context{body, input, regions, control};
    std::vector<ExpressionConstant> constants(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i)
      if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
    FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict; syntax.names = {u"field"};
    syntax.parameters.resize(frame.parameters);
    const auto draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
        graph, context, evaluation, syntax, {constants, 1}));
    const auto semantics = std::get<TreeSemantics>(VerifyExceptionTreeSemantics(
        graph, context, evaluation, draft.tree, {constants, 1}));
    test::Check(std::holds_alternative<SourceVariables>(PrepareSourceVariables(
        draft.tree, semantics.flow.original.get())));
    auto forged = evaluation;
    forged.result_saved.reset();
    rejected(forged);
    return graph.ops.size() + graph.edges.size();
  }
  if (!composed) {
    const auto failure = std::get<CallPlanFailure>(BuildPhasedCallPlan(graph, evaluation));
    test::Check(failure == CallPlanError::kReference &&
        std::get<CallReferenceError>(failure.cause) == CallReferenceError::kSavedAcrossEffect);
    // The builder's refusal is not a verifier gap: claiming the composition fails.
    auto forged = evaluation;
    forged.operations[callee->value] = {EvaluationKind::kInline, graph.ops[call->value].first_use, {}};
    rejected(forged);
    forged.phase_compositions.push_back(*call);
    rejected(forged);
    return graph.ops.size() + graph.edges.size();
  }
  if (variant == Variant::kUniformCopies) {
    test::Check(evaluation.exception_stage_domain == ExceptionStageDomain::kUniform);
    test::Check(!evaluation.exception_emission.groups.empty() && !evaluation.exception_emission.coverage.empty());
    auto changed = evaluation;
    changed.exception_emission.assignments[0].source = SpecialValue::kNull;
    test::Check(std::get<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)) == EvaluationError::kCatchState);
    changed = evaluation;
    ++changed.exception_emission.assignments[0].slot.value;
    rejected(changed);
    changed = evaluation;
    changed.exception_emission.groups[0].entry = *call;
    rejected(changed);
    changed = evaluation;
    if (early_pure) {
      changed.exception_emission.groups[0].entry = OpId{0};
      rejected(changed);  // An old pure definition is not the stage execution point.
      changed = evaluation;
    }
    changed.exception_emission.coverage.pop_back();
    rejected(changed);
    changed = evaluation;
    changed.exception_emission.bundles[changed.exception_emission.coverage[0].bundle].reset();
    rejected(changed);
    if (!chain) {
      const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
      const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
      const ExceptionTreeInput context{body, input, regions, control};
      std::vector<ExpressionConstant> constants(graph.ops.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i)
        if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
      FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
      syntax.strictness = Strictness::kStrict; syntax.names = {u"field"};
      syntax.parameters.resize(frame.parameters);
      const auto draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
          graph, context, evaluation, syntax, {constants, 1}));
      const auto semantics = std::get<TreeSemantics>(VerifyExceptionTreeSemantics(
          graph, context, evaluation, draft.tree, {constants, 1}));
      const auto& tree_flow = semantics.flow;
      test::Check(!tree_flow.shared_stages.empty());
      const auto stage = tree_flow.shared_stages.front();
      auto tree = draft.tree;
      auto& assignment = std::get<AssignmentExpr>(tree.expressions[stage.value].expression);
      const auto rhs = assignment.value;
      tree.expressions[rhs.value].expression = SymbolExpr{tree.parameters.back().symbol};
      test::Check(std::get<TreeSemanticError>(VerifyExceptionTreeSemantics(
          graph, context, evaluation, tree, {constants, 1})) == TreeSemanticError::kOperand);
      tree = draft.tree;
      const auto commit = tree_flow.catch_commits.front().front();
      std::get<AssignmentExpr>(tree.expressions[stage.value].expression).target =
          std::get<AssignmentExpr>(tree.expressions[commit.value].expression).target;
      test::Check(std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(graph, context, evaluation, tree)));
      tree = draft.tree;
      bool moved = false;
      for (const auto& node : draft.tree.statements) {
        const auto* block = std::get_if<BlockStmt>(&node.statement); if (!block) continue;
        for (std::uint32_t i = 0; i + 1 < block->child_count; ++i) {
          const auto at = block->first_child + i;
          const auto* expression = std::get_if<ExpressionStmt>(&tree.statements[tree.children[at].value].statement);
          if (!expression || expression->expression != stage) continue;
          std::swap(tree.children[at], tree.children[at + 1]); moved = true;
        }
      }
      test::Check(moved && std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(graph, context, evaluation, tree)));
      test::Check(std::holds_alternative<SourceVariables>(PrepareSourceVariables(draft.tree, tree_flow.original.get())));
      auto original = *tree_flow.original;
      original.exception_stages.front().entry = *call;
      test::Check(std::holds_alternative<TreeStructureError>(PrepareSourceVariables(draft.tree, &original)));
      original = *tree_flow.original;
      original.exception_stages.front().handler = graph.ops[call->value].block;
      test::Check(std::holds_alternative<TreeStructureError>(PrepareSourceVariables(draft.tree, &original)));
    }
  }
  // The representative is a summary, not permission to discard any original
  // exception source. Move each original throw to a different destination.
  for (std::size_t e = 0; e < graph.exceptional_exits.size(); ++e) {
    if (!graph.exceptional_exits[e].handler || graph.exceptional_exits[e].op.value > call->value) continue;
    if (variant == Variant::kUniformCopies && std::none_of(evaluation.exception_emission.coverage.begin(),
        evaluation.exception_emission.coverage.end(), [&](const auto& cover) { return cover.operation == graph.exceptional_exits[e].op; })) continue;
    auto changed_graph = graph;
    changed_graph.exceptional_exits[e].handler.reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(changed_graph, evaluation)));
  }
  test::Check(evaluation.phase_compositions.size() == 1 && evaluation.phase_compositions[0] == *call);
  for (const auto& selection : evaluation.phase_selections) test::Check(selection.execution == *call);
  auto forged = evaluation;
  forged.phase_compositions.clear();  // Inline callee without its composition proof.
  rejected(forged);
  forged = evaluation;
  forged.phase_compositions.push_back(*call);  // Duplicate root.
  rejected(forged);
  forged = evaluation;
  forged.phase_compositions.insert(forged.phase_compositions.begin(), *callee);  // Not a root.
  rejected(forged);
  forged = evaluation;
  forged.phase_selections[0].execution = *callee;  // Stale execution owner.
  rejected(forged);
  forged = evaluation;
  forged.operations[callee->value] = {EvaluationKind::kRoot, {}, {}};  // Snapshot claimed composed.
  rejected(forged);
  if (variant == Variant::kSelectionInput || variant == Variant::kSelectionCopy) {
    test::Check(evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection);
    forged = evaluation;
    forged.phase_prefix_domain = PhasePrefixDomain::kPredicate;
    rejected(forged);  // Each retained input needs its actual enclosure proof.
    test::Check(evaluation.phase_selections[0].prefix.size() == 1);
    forged = evaluation;
    const auto prefix = forged.phase_selections[0].prefix[0];
    forged.phase_selections[0].prefix.clear();
    forged.phase_prefixes[prefix.value].reset();  // Omitted retained getter event.
    rejected(forged);
  }
  return graph.ops.size() + graph.edges.size();
}
void NestedCut(bool copy) {
  // obj.outer(flag ? x : y, obj.inner(flag ? x : y, x + (flag ? x : y)))
  using abc::Opcode;
  constexpr std::uint8_t outer = 0, left = 1, inner = 2, first = 3, second = 4,
      obj = 5, flag = 6, x = 7, y = 8;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](Opcode code, std::initializer_list<std::uint8_t> args) {
    const auto word = static_cast<std::uint16_t>(code);
    bytes.push_back(static_cast<std::uint8_t>(word));
    if (word > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    bytes.insert(bytes.end(), args);
  };
  const auto select = [&] {
    emit(Opcode::kLDA_V8, {flag});
    emit(Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8, {0});
    emit(Opcode::kJNEZ_IMM8, {6});
    emit(Opcode::kLDA_V8, {x});
    emit(Opcode::kJMP_IMM8, {4});
    emit(Opcode::kLDA_V8, {y});
  };
  const auto method = [&](std::uint8_t slot) {
    emit(Opcode::kLDA_V8, {obj});
    emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {0, slot, 0});
    emit(Opcode::kSTA_V8, {slot});
  };
  method(outer);
  select();
  emit(Opcode::kSTA_V8, {left});
  method(inner);
  select();
  emit(Opcode::kSTA_V8, {first});
  select();
  emit(Opcode::kADD2_IMM8_V8, {0, x});
  emit(Opcode::kSTA_V8, {second});
  emit(Opcode::kLDA_V8, {inner});
  emit(Opcode::kCALLTHIS2_IMM8_V8_V8_V8, {0, obj, first, second});
  emit(Opcode::kSTA_V8, {second});
  if (copy) {
    emit(Opcode::kLDA_V8, {second});
    emit(Opcode::kSTA_V8, {second});
  }
  emit(Opcode::kLDA_V8, {outer});
  emit(Opcode::kCALLTHIS2_IMM8_V8_V8_V8, {0, obj, left, second});
  emit(Opcode::kRETURN, {});
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  emit(Opcode::kRETURN, {});
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {0}; region.length = handler_pc; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {handler_pc}; handler.length = 1;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 4, {}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage, {}, {}, CallResultValues::kLanguage,
      FrameReceiver::kUnknown, ArithmeticSemantics::kSourceNumeric));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, IncomingCells::kReject));
  test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, plan)));
  std::vector<OpId> calls;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueInvoke>(graph.ops[i].operation)) calls.push_back({i});
  test::Check(calls.size() == 2 && plan.phase_selections.size() == 3);
  // Replay the argument cut of an independently proposed outer composition.
  // The nested call has its own complete reference and argument sequence.
  if (plan.phase_compositions.empty()) plan.phase_compositions.push_back(calls.back());
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, plan)));
  const auto inner_use = graph.ops[calls.front().value].first_use;
  const auto owner = std::ranges::find(plan.phase_references, std::optional{inner_use});
  test::Check(owner != plan.phase_references.end());
  *owner = graph.ops[calls.back().value].first_use;
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, plan)));
}
}  // namespace
int main(int argc, char** argv) {
  CheckSelectedBase();
  if (argc == 2 && std::string_view(argv[1]) == "--catch-anchor") {
    CatchAtNonthrowingAnchor();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--nested-receiver-replay") {
    NestedPathReceiverReplay();
    SavedLexicalReceiverCensus();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--later-eager") {
    for (const auto profile : {abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
      for (const auto variant : {Variant::kLaterEager, Variant::kLaterEagerCopy, Variant::kLaterEagerSplit,
                                 Variant::kLaterEagerForeign, Variant::kDirectEager, Variant::kDirectEagerCopy,
                                 Variant::kDirectEagerSplit, Variant::kDirectEagerForeign, Variant::kDirectEagerOutsideTry})
        Run(profile, variant);
    return 0;
  }
  test::Check(argc == 1);
  NestedCut(false);
  NestedCut(true);
  CatchAtNonthrowingAnchor();
  for (const auto variant : {Variant::kDirectEager, Variant::kDirectEagerCopy, Variant::kDirectEagerSplit,
                             Variant::kDirectEagerForeign, Variant::kDirectEagerOutsideTry})
    Run(abc::ProfileId::kDynamic1206, variant);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
    Run(profile, Variant::kUniformCopies, 0, true);
  std::uint64_t early_work = 0;
  for (const auto count : {200U, 201U, 400U, 800U}) {
    const auto work = Run(abc::ProfileId::kDynamic1206, Variant::kUniformCopies, count, true);
    if (early_work) test::Check(work < 3 * early_work);
    early_work = work;
  }
  SelectionScopeDomains();
  CorridorCoordinatesAndStorage();
  InlineRootWalkStorage();
  SparseNestedSelectionStorage();
  DenseNestedPathStorage();
  NestedPathOwnership();
  SelectionMeets();
  PredicateAncestry();
  BoundaryCounts();
  StageCounts();
  StageCountsOnExecutablePaths();
  for (const auto variant : {Variant::kForwardedArm, Variant::kForwardedArmCopies, Variant::kForwardedArmEffect})
    Run(abc::ProfileId::kDynamic1206, variant, 3);
  std::uint64_t forwarding_work = 0;
  for (const auto count : {200U, 201U, 400U}) {
    const auto work = Run(abc::ProfileId::kDynamic1206, Variant::kForwardedArmCopies, count);
    if (forwarding_work) test::Check(work < 3 * forwarding_work);
    forwarding_work = work;
  }
  for (const auto variant : {Variant::kCondition, Variant::kConditionCopies, Variant::kConditionForeign, Variant::kConditionEscape,
                             Variant::kMixedCondition, Variant::kMixedCopies, Variant::kMixedSplit, Variant::kMixedForeign, Variant::kMixedEscape,
                             Variant::kMixedSpan, Variant::kMixedSpanCopies, Variant::kMixedSpanSplit}) {
    std::uint64_t previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = Run(abc::ProfileId::kDynamic1206, variant, count);
      if (count == 400 || count == 800) test::Check(work < 3 * previous);
      previous = work;
    }
  }
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                            abc::ProfileId::kDynamic1301})
    for (const auto variant : {Variant::kBase, Variant::kForeignBefore, Variant::kForeignAfterJoin,
                               Variant::kCallOutsideTry, Variant::kCatchCopies, Variant::kUniformCopies, Variant::kExtraUse,
                               Variant::kSelectionInput, Variant::kSelectionCopy, Variant::kSelectionForeign,
                               Variant::kSelectionEscape, Variant::kSelectionValue})
      Run(profile, variant);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
    for (const auto variant : {Variant::kMixedCondition, Variant::kMixedCopies, Variant::kMixedSplit,
                               Variant::kMixedForeign, Variant::kMixedEscape}) Run(profile, variant, 1);
  // A failing chain must not be re-expanded per candidate: linear planner work.
  // A run of pure wrappers is not rescanned per consumer either.
  for (const auto variant : {Variant::kChain, Variant::kPureChain, Variant::kSelectionInput,
                            Variant::kSelectionValue, Variant::kUniformCopies}) {
    std::uint64_t previous = 0;
    for (const auto count : {200U, 201U, 400U, 800U}) {
      const auto work = Run(abc::ProfileId::kDynamic1206, variant, count);
      if (count == 400 || count == 800) test::Check(work < 3 * previous);
      previous = work;
    }
  }
}
