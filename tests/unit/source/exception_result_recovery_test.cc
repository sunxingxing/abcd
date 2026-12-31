// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/exception_stage_recovery.h"
#include "../../../src/source/tree_checks.h"
#include "../../../src/source/recovery_projection.h"
#include "../../../src/source/definition_elision.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::source;
struct Fixture {
  OriginalFlow original;
  RecoveryFlow flow;
  Fixture(std::uint32_t count, bool coincident, bool relayed = false, bool first_throw = true) {
    flow.original = &original;
    flow.events.resize(count * 6 + 1); flow.terminal = FlowPoint{count * 6};
    const FlowPoint thrown{relayed ? flow.terminal.value + 1 : flow.terminal.value};
    if (relayed) {
      flow.events.emplace_back();
      Link(thrown.value, flow.terminal.value, FlowCompletion::kThrow);
    }
    flow.expressions.resize(count * 2); flow.bindings.resize(count);
    flow.original_results.resize(count * 2); flow.original_actions.resize(count * 2);
    flow.original_phases.resize(count * 3 + 1); flow.original_exceptions.resize(count);
    original.operations.resize(count * 2); original.values.resize(count);
    original.phases.resize(count * 3 + 1);
    original.definitions = OriginalDefinitions<ExprId>(count * 2);
    const analysis::WorkBlockId handler{count * 3};
    original.phases[handler.value].phase = analysis::ExceptionPhase::kCatch;
    flow.original_phases[handler.value] = flow.terminal;
    for (std::uint32_t i = 0; i < count * 6; ++i) Link(i, i + 1);
    for (std::uint32_t i = 0; i < count; ++i) {
      const analysis::OpId producer{i * 2}, call{i * 2 + 1};
      const analysis::WorkBlockId before{i * 3}, commit{i * 3 + 1}, invoke{i * 3 + 2};
      const FlowPoint entry{i * 6}, normal{i * 6 + 1}, write{i * 6 + (coincident ? 1U : 2U)}, query{i * 6 + 3};
      const ExprId input{i}, assignment{count + i};
      original.operations[producer.value].result = analysis::ValueId{i};
      original.operations[producer.value].result_expression = input;
      original.operations[producer.value].life = analysis::ValueLife::kLive;
      original.operations[call.value].life = analysis::ValueLife::kLive;
      original.values[i] = {analysis::OpResult{producer, commit}, analysis::ValueKinds::Language(), {}};
      original.phases[before.value].phase = analysis::ExceptionPhase::kBefore;
      original.phases[before.value].operation = producer;
      original.phases[commit.value].phase = analysis::ExceptionPhase::kCommit;
      original.phases[commit.value].operation = producer;
      original.phases[invoke.value].phase = analysis::ExceptionPhase::kBefore;
      original.phases[invoke.value].operation = call;
      flow.original_phases[before.value] = entry; flow.original_phases[commit.value] = normal;
      flow.original_phases[invoke.value] = query;
      flow.original_results[producer.value] = FlowOriginalResult{input, entry, normal};
      flow.original_actions[call.value] = FlowOriginalAction{query, FlowPoint{query.value + 1}, {thrown, {}}};
      original.edges.push_back({invoke, handler, analysis::FlowEdgeKind::kException, 0});
      original.exceptional_exits.push_back({call, {}, analysis::LanguageEffect::kNone, {}});
      original.definitions.Store(assignment, {
          OriginalResultDefinition{producer, analysis::ValueId{i}, input}, SymbolId{i}, input});
      original.exception_stages.push_back({assignment, input, producer, call, analysis::EdgeId{i}, handler});
      flow.expressions[input.value] = flow.expressions[assignment.value] = entry;
      flow.bindings[i].kind = BindingKind::kCompilerTemporary;
      flow.bindings[i].exposure = FlowBindingExposure::kPrivate;
      FlowDefinition definition{write, SymbolId{i}, FlowDefinitionKind::kAssignment};
      definition.value = input; definition.write = assignment; definition.effect = FlowWriteEffect::kInert;
      flow.definitions.push_back(definition);
      flow.events[write.value].kind = FlowEventKind::kDefinition;
      flow.events[write.value].definition = FlowDefinitionId{i};
      Link(entry.value, flow.terminal.value, FlowCompletion::kThrow);
      if (i || first_throw) Link(query.value, thrown.value, FlowCompletion::kThrow);
    }
    for (auto& definition : flow.definitions)
      definition.original = original.definitions.Find(*definition.write);
  }
  void ReversePoints() {
    const auto point = [&](FlowPoint& at) { at.value = static_cast<std::uint32_t>(flow.events.size() - 1 - at.value); };
    point(flow.entry); point(flow.terminal);
    for (auto& edge : flow.edges) { point(edge.from); point(edge.to); }
    for (auto& definition : flow.definitions) point(definition.point);
    for (auto& expression : flow.expressions) point(expression);
    for (auto& result : flow.original_results) if (result) { point(result->entry); point(result->normal); }
    for (auto& action : flow.original_actions) if (action) {
      point(action->before); if (action->normal) point(*action->normal); point(action->exceptions.thrown);
      if (action->exceptions.finalizer) point(*action->exceptions.finalizer);
    }
    for (auto& phase : flow.original_phases) if (phase) point(std::get<FlowPoint>(*phase));
    std::reverse(flow.events.begin(), flow.events.end());
  }
  void Link(std::uint32_t from, std::uint32_t to, FlowCompletion completion = FlowCompletion::kNormal) {
    const auto id = flow.edges.size();
    flow.edges.push_back({FlowPoint{from}, FlowPoint{to}, completion,
        flow.events[to].incoming, flow.events[from].outgoing});
    flow.events[to].incoming = flow.events[from].outgoing = id;
  }
};
void Verify(Fixture& fixture,
            std::span<const FlowCloseFailureArrival> close_failures = {}) {
  // Normal-result writes have their own count proof; no fake prefix stage is
  // returned for the old before-expression checker.
  test::Check(VerifyExceptionStageRecovery(fixture.flow, nullptr, nullptr, nullptr, close_failures).empty());
  RequireTree(ExceptionStageCountsMatch(fixture.flow), TreeStructureError::kOwnership);
}
void ConservativeCompletion() {
  Fixture fixture(1, false);
  // A bootstrap assignment can still throw until the joint initialization
  // solver proves its store. Correspondence is valid; count is not yet valid.
  fixture.Link(1, fixture.flow.terminal.value, FlowCompletion::kThrow);
  test::Check(VerifyExceptionStageRecovery(fixture.flow).empty());
  test::Check(!ExceptionStageCountsMatch(fixture.flow));
}
void RelayedResult() {
  enum class Change { kNone, kWrongAction, kWrongEntry, kWrongHandler, kCleanup, kStaleSnapshot };
  for (const bool saved : {false, true}) for (const auto change : {Change::kNone, Change::kWrongAction, Change::kWrongEntry,
                            Change::kWrongHandler, Change::kCleanup, Change::kStaleSnapshot}) {
    Fixture fixture(1, false, true);
    auto& action = *fixture.flow.original_actions[1];
    const auto relay = action.exceptions.thrown;
    if (saved) {
      auto& stage = fixture.original.exception_stages.front();
      stage.entry = stage.operation;
      stage.after_operands = true;
      fixture.original.definitions.Find(stage.assignment)->origin =
          OriginalSavedDefinition{analysis::IntegerLiteral{7}, stage.operation};
      fixture.flow.events[fixture.flow.expressions[stage.root.value].value].owner = StmtId{0};
      fixture.flow.events[action.before.value].owner = StmtId{0};
    }
    fixture.flow.original_exceptions[0] = FlowOriginalException{
        change == Change::kWrongAction ? FlowPoint{action.before.value - 1} : action.before,
        change == Change::kWrongHandler ? relay : fixture.flow.terminal,
        change == Change::kWrongEntry ? fixture.flow.terminal : relay};
    if (change == Change::kCleanup) action.exceptions.finalizer = relay;
    if (change == Change::kStaleSnapshot) {
      fixture.flow.events[2].definition.reset();
      fixture.flow.events[4].definition = FlowDefinitionId{0};
      fixture.flow.definitions[0].point = FlowPoint{4};
    }
    bool accepted = false;
    try {

      test::Check(VerifyExceptionStageRecovery(fixture.flow).empty() != saved);
      test::Check(ExceptionStageCountsMatch(fixture.flow));
      accepted = true;
    }
    catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (change == Change::kNone));
  }
}
void SharedResult() {
  Fixture fixture(2, true);
  // Two nested private assignments consume one normally completed value.
  // The enclosing assignment's current RHS is the inner assignment, while
  // the original operand proof identifies their common result expression.
  *fixture.original.definitions.Find(ExprId{3}) = OriginalSourceDefinition{
      OriginalResultDefinition{analysis::OpId{0}, analysis::ValueId{0}, ExprId{2}}, SymbolId{1}, ExprId{0}};
  fixture.original.exception_stages[1].root = ExprId{0};
  fixture.original.exception_stages[1].entry = analysis::OpId{0};
  fixture.flow.events[7].definition.reset();
  fixture.flow.events[2].definition = FlowDefinitionId{1};
  fixture.flow.definitions[1].point = FlowPoint{2};
  fixture.flow.definitions[1].value = ExprId{2};
  fixture.flow.expressions[3] = FlowPoint{0};
  Verify(fixture);
  const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(fixture.flow));
  test::Check(demand.definitions[0] && demand.definitions[1]);
  fixture.flow.definitions[1].value = ExprId{1};
  bool rejected = false;
  try { Verify(fixture); }
  catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  test::Check(rejected);
  fixture.flow.definitions[1].value = ExprId{2};
  // Declaration recovery may retain the same original result with a statement
  // write site. Resolve it by checked input/binding, not the old expression ID.
  fixture.flow.definitions[1].write.reset();
  fixture.flow.definitions[1].declaration = StmtId{0};
  fixture.flow.definitions[1].kind = FlowDefinitionKind::kInitializer;
  fixture.flow.events[2].discarded = DiscardedId{0};
  fixture.flow.discarded.push_back({StmtId{0}, ExpressionEvaluation::kInert, SymbolId{1}, ExprId{2}});
  Verify(fixture);
  const auto live = std::get<FlowDemand>(AnalyzeFlowDemand(fixture.flow));
  test::Check(live.definitions[1] && live.retained[0]);
  test::Check(std::get<BindingElisions>(FindUnusedBindings(fixture.flow, live)).declarations.empty());
}
void EquivalentResultReads() {
  for (const bool changed : {false, true}) for (const bool direct : {false, true}) {
    Fixture fixture(2, false);
    const SymbolId saved{0}, input{1};
    fixture.flow.actions.resize(fixture.flow.expressions.size());
    for (std::uint32_t i = 0; i < 2; ++i) {
      const FlowPoint read{i * 6 + 1};
      fixture.flow.events[read.value].read = input;
      fixture.flow.events[read.value].expression = ExprId{i};
      fixture.flow.actions[i] = FlowAction{read, FlowPoint{read.value + 1}, {fixture.flow.terminal, {}}};
    }
    // Two original throw sites share a native operation boundary. The second
    // normal-result save reaches it. Source can represent both only if it
    // captured the same binding version.
    fixture.original.definitions.Find(ExprId{3})->binding = saved;
    fixture.flow.definitions[1].binding = saved;
    fixture.flow.original_actions[1]->before = FlowPoint{9};
    fixture.flow.definitions.push_back({FlowPoint{0}, input, FlowDefinitionKind::kInitializer});
    fixture.flow.events[0].definition = FlowDefinitionId{2};
    if (changed) {
      fixture.flow.definitions.push_back({FlowPoint{5}, input, FlowDefinitionKind::kAssignment});
      fixture.flow.events[5].definition = FlowDefinitionId{3};
    }
    if (!direct) fixture.flow.events[7].expression = ExprId{0}; // An enclosing expression's entry read.
    bool accepted = false;
    try { Verify(fixture); accepted = true; }
    catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (!changed && direct));
  }
}
void EquivalentResultLiterals() {
  enum class Change { kNone, kOtherLiteral, kMissingLiteral, kOtherValue };
  for (const auto change : {Change::kNone, Change::kOtherLiteral,
                            Change::kMissingLiteral, Change::kOtherValue}) {
    Fixture fixture(2, false);
    const SymbolId saved{0}, input{1};
    const ExprId first{0}, second{1};
    fixture.original.definitions.Find(ExprId{3})->binding = saved;
    fixture.flow.definitions[1].binding = saved;
    fixture.flow.original_actions[1]->before = fixture.flow.original_actions[3]->before;
    // The inputs are exact result expressions, but source projection has
    // replaced both symbol reads with literals. The shared action encounters
    // the second save, while the first raw exception stage still demands its
    // own operand.
    FunctionTree tree{};
    tree.expressions = {{SymbolExpr{input}, {}}, {SymbolExpr{input}, {}}};
    std::vector<std::optional<PrimitiveId>> read_literals{PrimitiveId{0}, PrimitiveId{0}};
    if (change == Change::kOtherLiteral) read_literals[second.value] = PrimitiveId{1};
    if (change == Change::kMissingLiteral) read_literals[second.value].reset();
    if (change == Change::kOtherValue) fixture.flow.definitions[1].value = first;
    const std::vector<std::optional<PrimitiveId>> binding_literals(fixture.flow.bindings.size());
    const LegacyFlowProjection projection{.literals = binding_literals, .read_literals = read_literals};
    bool accepted = false;
    try {
      test::Check(VerifyExceptionStageRecovery(fixture.flow, &tree, &projection).empty());
      accepted = ExceptionStageCountsMatch(fixture.flow);
    } catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (change == Change::kNone));
    // Only an unpublished transport trial may decline the move. Rechecking
    // the same inputs without the trial must still report the original error.
    const std::array<std::optional<SymbolId>, 2> moves{input, std::nullopt};
    fixture.flow.original_actions[1]->before = FlowPoint{10};
    fixture.Link(10, fixture.flow.terminal.value, FlowCompletion::kThrow);
    auto trial = projection;
    trial.transported_reads = moves;
    bool rejected = false;
    try {
      (void)VerifyExceptionStageRecovery(fixture.flow, &tree, &trial);
    } catch (TreeStructureError error) {
      test::Check(change == Change::kOtherValue && error == TreeStructureError::kOwnership);
      continue;
    } catch (const UnpairedExceptionStages& conflict) {
      test::Check(conflict.nodes == fixture.flow.events.size() &&
                  conflict.edges == fixture.flow.ActiveEdgeCount());
      rejected = true;
    }
    test::Check(rejected == (change != Change::kNone));
  }
}
void ProjectedSavedReads() {
  enum class Change { kNone, kMissingProjection, kDifferentOperand, kInterveningWrite, kWrongReadSite,
                      kExposedCopy, kCopyCallback, kCopySuspend, kEffectSuspend, kDirectCallback };
  for (const auto change : {Change::kNone, Change::kMissingProjection, Change::kDifferentOperand,
                            Change::kInterveningWrite, Change::kWrongReadSite, Change::kExposedCopy,
                            Change::kCopyCallback, Change::kCopySuspend, Change::kEffectSuspend, Change::kDirectCallback}) {
    Fixture fixture(2, false);
    auto& flow = fixture.flow;
    auto& original = fixture.original;
    constexpr SymbolId saved{0}, observed{1};
    constexpr ExprId source{0}, repeated{1}, replacement{4}, root{3};
    constexpr StmtId owner{1};
    constexpr FlowPoint query{9};
    flow.expressions.push_back(FlowPoint{1});
    flow.actions.resize(flow.expressions.size());
    flow.events[flow.expressions[root.value].value].owner = owner;
    flow.events[query.value].owner = owner;
    original.canonical_values = {analysis::ValueId{0},
        analysis::ValueId{change == Change::kDifferentOperand ? 1U : 0U}};
    for (const auto id : {replacement, repeated}) {
      const FlowPoint point{id == replacement ? 1U : 7U};
      flow.actions[id.value] = FlowAction{point, FlowPoint{point.value + 1}, {flow.terminal, {}}};
      auto& event = flow.events[point.value];
      event.kind = FlowEventKind::kRead;
      event.read = observed;
      event.expression = id == replacement && change == Change::kWrongReadSite ? source : id;
    }
    for (auto& stage : original.exception_stages) {
      auto& definition = *original.definitions.Find(stage.assignment);
      definition = {OriginalSavedDefinition{analysis::ValueId{definition.input.value}, stage.operation},
          saved, definition.input};
      stage.entry = stage.operation;
      stage.root = root;
      stage.after_operands = true;
      flow.original_actions[stage.operation.value]->before = query;
    }
    flow.definitions[1].binding = saved;
    flow.events[0].definition = FlowDefinitionId{2};
    flow.definitions.push_back({FlowPoint{0}, observed, FlowDefinitionKind::kInitializer});
    constexpr SymbolId local{2};
    constexpr ExprId copy_input{5};
    const OriginalSourceDefinition origin{
        OriginalResultDefinition{analysis::OpId{0}, analysis::ValueId{0}, copy_input}, local, copy_input};
    const bool copied = change == Change::kExposedCopy || change == Change::kCopyCallback ||
                        change == Change::kCopySuspend || change == Change::kEffectSuspend;
    if (copied || change == Change::kDirectCallback) {
      flow.bindings[observed.value].exposure = FlowBindingExposure::kObservable;
      if (change == Change::kCopyCallback || change == Change::kDirectCallback || change == Change::kEffectSuspend) {
        flow.events[3].kind = FlowEventKind::kEvaluation;
        flow.events[3].effect = ExpressionEvaluation::kRequired;
        flow.events[3].effects = SourceEffects{change == Change::kEffectSuspend
            ? analysis::LanguageEffect::kSuspension : analysis::LanguageEffect::kUserCode};
      }
      if (change == Change::kCopySuspend) flow.events[3].kind = FlowEventKind::kSuspend;
    }
    if (copied) {
      flow.bindings.resize(3);
      flow.bindings[local.value].kind = BindingKind::kCompilerTemporary;
      flow.bindings[local.value].exposure = FlowBindingExposure::kPrivate;
      flow.expressions.push_back(FlowPoint{4});
      flow.actions.push_back(FlowAction{FlowPoint{4}, FlowPoint{5}, {flow.terminal, {}}});
      flow.events[4].kind = FlowEventKind::kRead;
      flow.events[4].expression = copy_input;
      flow.events[4].read = observed;
      flow.events[5].kind = FlowEventKind::kDefinition;
      flow.events[5].definition = FlowDefinitionId{3};
      FlowDefinition copy{FlowPoint{5}, local, FlowDefinitionKind::kInitializer};
      copy.copy = observed;
      copy.value = copy_input;
      copy.original = &origin;
      flow.definitions.push_back(copy);
      flow.events[7].read = local;
    }
    if (change == Change::kInterveningWrite) {
      flow.events[5].definition = FlowDefinitionId{3};
      flow.definitions.push_back({FlowPoint{5}, observed, FlowDefinitionKind::kAssignment});
    }
    std::vector<FlowOptionalId<ExprId>> projected_reads(flow.expressions.size());
    if (change != Change::kMissingProjection) projected_reads[source.value] = replacement;
    bool accepted = false;
    try {
      test::Check(!VerifyExceptionStageRecovery(flow, nullptr, nullptr, nullptr, {}, projected_reads).empty());
      accepted = true;
    } catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (change == Change::kNone || change == Change::kExposedCopy));
  }
}
void EquivalentReceiverSnapshots() {
  enum class Change { kNone, kMissingTree, kForeignOwner, kOtherEvaluation,
                      kBypassNormalRead, kExceptionToLaterRead };
  const auto verify = [](std::uint32_t count, Change change) {
    Fixture fixture(count, false);
    auto& flow = fixture.flow;
    const FunctionOwnerId owner{1};
    FunctionTree tree{};
    tree.owner = owner;
    tree.callable = CallableKind::kDerivedConstructor;
    const SymbolId slot{0};
    const StmtId statement{1};
    const FlowPoint shared_before{(count - 1) * 6 + 3};
    const ExprId shared_root{count};
    flow.actions.resize(flow.expressions.size());
    flow.events[flow.expressions[shared_root.value].value].owner = statement;
    flow.events[shared_before.value].owner = statement;
    for (std::uint32_t i = 0; i < count; ++i) {
      const ExprId input{i};
      const FlowPoint read{i * 6 + 1}, normal{read.value + 1};
      tree.expressions.push_back({ThisExpr{i == 1 && change == Change::kForeignOwner ?
          FunctionOwnerId{2} : owner}, {}});
      auto& stage = fixture.original.exception_stages[i];
      stage.root = shared_root;
      stage.entry = stage.operation;
      stage.after_operands = true;
      flow.original_actions[stage.operation.value]->before = shared_before;
      auto& origin = *fixture.original.definitions.Find(stage.assignment);
      origin = OriginalSourceDefinition{OriginalSavedDefinition{analysis::ValueId{i}, stage.entry.value()}, slot, input};
      flow.definitions[i].binding = slot;
      flow.events[read.value].kind = FlowEventKind::kEvaluation;
      flow.events[read.value].expression = i == 1 && change == Change::kOtherEvaluation ? ExprId{0} : input;
      flow.actions[i] = FlowAction{read, normal, {flow.terminal, {}}};
      fixture.Link(read.value, flow.terminal.value, FlowCompletion::kThrow);
    }
    if (change == Change::kBypassNormalRead) fixture.Link(0, 2);
    if (change == Change::kExceptionToLaterRead) {
      // The second save supplies the shared action. Its own read must still
      // be checked if control reaches it after the first read threw.
      fixture.Link(1, 7, FlowCompletion::kThrow);
      fixture.original.exception_stages.erase(fixture.original.exception_stages.begin());
    }
    bool accepted = false;
    try {
      const auto* source = change == Change::kMissingTree ? nullptr : &tree;
      test::Check(!VerifyExceptionStageRecovery(flow, source).empty());
      accepted = true;
    } catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (change == Change::kNone || change == Change::kExceptionToLaterRead));
    for (std::uint32_t i = 0; i < count; ++i)
      test::Check(flow.events[i * 6 + 1].initialized_receiver_read == (i > 0 && change == Change::kNone));
    return flow.events.size();
  };
  for (const auto change : {Change::kMissingTree, Change::kForeignOwner, Change::kOtherEvaluation,
                            Change::kBypassNormalRead, Change::kExceptionToLaterRead})
    verify(2, change);
  for (auto count : {2U, 200U, 201U, 400U, 800U}) {
    verify(count, Change::kNone);
  }
}
void RetainedWrites() {
  Fixture fixture(2, false);
  FlowDemand demand; demand.definitions.resize(2);
  auto built = PlanDefinitionElisions(fixture.flow, demand);
  test::Check(std::holds_alternative<DefinitionElisions>(built));
  test::Check(std::get<DefinitionElisions>(built).writes.empty());
  fixture.original.exception_stages.clear();
  built = PlanDefinitionElisions(fixture.flow, demand);
  test::Check(std::holds_alternative<DefinitionElisions>(built));
  test::Check(std::get<DefinitionElisions>(built).writes.size() == 2);
}
void ComposedPrefixSnapshots() {
  // A statement evaluates two throwing operands after two saves. The last
  // save reaches both throw ports, including the nested operand.
  enum class Case { kNested, kDifferentValue, kSeparateEntries, kDuplicateExit };
  for (bool reverse : {false, true}) for (auto mode : {Case::kNested, Case::kDifferentValue,
                                                      Case::kSeparateEntries, Case::kDuplicateExit}) {
    const bool different = mode == Case::kDifferentValue;
    const bool separate = mode == Case::kSeparateEntries;
    Fixture fixture(2, false);
    auto& flow = fixture.flow;
    for (auto& event : flow.events) event.owner = StmtId{0};
    for (std::uint32_t i = 0; i < 2; ++i) {
      auto& stage = fixture.original.exception_stages[i];
      auto& definition = flow.definitions[i];
      flow.events[definition.point.value].definition.reset();
      definition.binding = SymbolId{0};
      auto& saved = *fixture.original.definitions.Find(stage.assignment);
      saved.binding = definition.binding;
      stage.entry = stage.operation;
      saved.origin = OriginalSavedDefinition{analysis::IntegerLiteral{different && i ? 8 : 7}, stage.operation};
      flow.expressions[i] = FlowPoint{(i != 0) != separate ? 3U : 9U};
    }
    if (separate) {
      // Both throws see the later save, but the first expression has
      // already started. Its own count boundary must remain independent.
      flow.original_actions[1] = flow.original_actions[3];
    } else std::swap(flow.original_actions[1], flow.original_actions[3]);
    if (mode == Case::kDuplicateExit)
      fixture.original.exception_stages.push_back(fixture.original.exception_stages.front());
    flow.events[8].kind = FlowEventKind::kControl;
    for (std::uint32_t i = 0; i < 2; ++i) {
      const auto point = separate && i ? 8U : i + 1;
      flow.definitions[i].point = FlowPoint{point};
      flow.events[point].kind = FlowEventKind::kDefinition;
      flow.events[point].definition = FlowDefinitionId{i};
    }
    if (reverse) fixture.ReversePoints();
    bool accepted = false;
    try {
      flow.stage_boundaries = VerifyExceptionStageRecovery(flow);
      accepted = ExceptionStageCountsMatch(flow);
      test::Check(flow.stage_boundaries.size() == (separate ? 4U : 3U));
    } catch (TreeStructureError error) {
      test::Check(error == TreeStructureError::kOwnership);
    }
    test::Check(accepted == !different);
  }
}
void ShadowedPrefix(bool shared) {
  // The first save belongs to the last throw, reached only after another
  // expression that can itself throw. All three writes stay in the flow.
  enum class Case { kEqual, kOtherValue, kBypass, kThrow, kRepeated };
  for (bool reverse : {false, true}) for (auto mode : {Case::kEqual, Case::kOtherValue,
           Case::kBypass, Case::kThrow, Case::kRepeated}) {
    // With a shared shadow, a later private write without its own
    // boundary supplies both throws. No throw precedes the inner entry.
    Fixture fixture(3, false, false, !shared);
    auto& flow = fixture.flow;
    for (auto& event : flow.events) event.owner = StmtId{0};
    for (auto& definition : flow.definitions) flow.events[definition.point.value].definition.reset();
    const unsigned points[]{1, 2, shared ? 3U : 8U};
    const unsigned entries[]{15, shared ? 4U : 3U, 9};
    const auto actions = flow.original_actions;
    for (std::uint32_t i = 0; i < 3; ++i) {
      auto& stage = fixture.original.exception_stages[i];
      stage.entry = stage.operation;
      auto& definition = flow.definitions[i];
      auto& saved = *fixture.original.definitions.Find(stage.assignment);
      saved.binding = definition.binding = SymbolId{0};
      saved.origin = OriginalSavedDefinition{
          analysis::IntegerLiteral{mode == Case::kOtherValue && i == 1 ? 8 : 7}, stage.operation};
      definition.point = FlowPoint{points[i]};
      auto& event = flow.events[points[i]];
      event.kind = FlowEventKind::kDefinition;
      event.definition = FlowDefinitionId{i};
      flow.expressions[i] = FlowPoint{entries[i]};
      const auto action = shared ? (i == 0 ? 5 : 3) : ((i + 2) % 3) * 2 + 1;
      flow.original_actions[i * 2 + 1] = actions[action];
    }
    if (shared) fixture.original.exception_stages.resize(2);
    if (mode == Case::kBypass) fixture.Link(0, 2);
    if (mode == Case::kThrow) fixture.Link(1, flow.terminal.value, FlowCompletion::kThrow);
    if (mode == Case::kRepeated) fixture.Link(2, 2);
    if (reverse) fixture.ReversePoints();
    bool accepted = false;
    try {
      flow.stage_boundaries = VerifyExceptionStageRecovery(flow);
      accepted = ExceptionStageCountsMatch(flow);
    } catch (TreeStructureError error) {
      test::Check(error == TreeStructureError::kOwnership);
    }
    test::Check(accepted == (mode == Case::kEqual));
  }
}
void RetainedBeforeSnapshots() {
  Fixture fixture(2, false);
  auto& flow = fixture.flow;
  auto& original = fixture.original;
  // No source read currently needs either storage slot. A verified Before
  // boundary still consumes the first write. The expression boundary alone
  // carries no write obligation for the second.
  for (std::uint32_t i = 0; i < flow.definitions.size(); ++i) {
    auto& definition = flow.definitions[i];
    original.definitions.Find(*definition.write)->origin =
        OriginalSavedDefinition{analysis::IntegerLiteral{7}, analysis::OpId{i * 2 + 1}};
    flow.events[definition.point.value].discarded = DiscardedId{i};
    flow.discarded.push_back({StmtId{i}, ExpressionEvaluation::kInert, SymbolId{i}, *definition.write});
  }
  flow.stage_boundaries = {
      {flow.definitions[0].point, ExprId{0}, FlowStageBoundaryKind::kStage},
      {flow.definitions[1].point, ExprId{1}, FlowStageBoundaryKind::kExpression},
  };
  const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(flow));
  test::Check(demand.definitions[0] && demand.retained[0] &&
      !demand.definitions[1] && !demand.retained[1]);
}
void InitializedGuardExclusion() {
  enum class Change { kNone, kMissingRoute, kDifferentRead, kDifferentHandler, kLiveThrow };
  for (const auto change : {Change::kNone, Change::kMissingRoute, Change::kDifferentRead,
                           Change::kDifferentHandler, Change::kLiveThrow}) {
    Fixture fixture(1, false);
    auto& original = fixture.original;
    auto& flow = fixture.flow;
    const auto& stage = original.exception_stages.front();
    const auto load = stage.entry.value();
    const auto guard = stage.operation;
    const auto value = *original.operations[load.value].result;
    const auto expression = stage.root;
    const auto read = flow.original_results[load.value]->entry;
    const auto success = flow.original_results[load.value]->normal;
    original.operations[guard.value].evidence.Edit().initialized_guard = OriginalInitializedGuard{load, value};
    original.cells.emplace();
    original.cells->bindings.push_back({{analysis::CapturedDepth{0}, {}}, SymbolId{0}, ScopeId{0}});
    original.cells->references.resize(original.operations.size());
    original.cells->references[load.value] = OriginalCellReference{CellId{0}, CellAccessKind::kLoad, expression};
    flow.bindings[0].lifetime = EnclosingBindingLifetime{};
    flow.original_cell_units.push_back(FlowOriginalUnit{{}, flow.bindings[0].lifetime, {}, {}});
    flow.references.push_back({read, SymbolId{0}, FlowReferenceKind::kRead, expression});
    flow.original_cell_references.resize(original.operations.size());
    flow.original_cell_references[load.value] = FlowReferenceId{0};
    flow.original_actions[load.value] = FlowOriginalAction{read, success, {flow.terminal, {}}};
    flow.original_actions[guard.value].reset();
    flow.original_exceptions.front() = FlowExcludedGuardFailure{expression, read, flow.terminal};
    flow.events[read.value].expression = expression;
    flow.events[read.value].discarded = DiscardedId{0};
    flow.discarded.push_back({StmtId{0}, ExpressionEvaluation::kInert});
    switch (change) {
      case Change::kNone: break;
      case Change::kMissingRoute: flow.original_exceptions.front().reset(); break;
      case Change::kDifferentRead: flow.references.front().site = stage.assignment; break;
      case Change::kDifferentHandler: flow.original_actions[load.value]->exceptions.thrown = success; break;
      case Change::kLiveThrow: {
        auto coverage = stage;
        coverage.operation = load;
        coverage.edge = analysis::EdgeId{1};
        original.exception_stages.push_back(coverage);
        original.edges.push_back({analysis::WorkBlockId{0}, coverage.handler, analysis::FlowEdgeKind::kException, 0});
        original.exceptional_exits.push_back({load, {}, analysis::LanguageEffect::kNone, {}});
        flow.original_exceptions.push_back(FlowOriginalException{read, flow.terminal});
        break;
      }
    }
    // The original guard cannot observe this later write. The actual load
    // still cannot borrow that exclusion, even with the same snapshot slot.
    bool accepted = false;
    try { Verify(fixture); accepted = true; }
    catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (change == Change::kNone));
    if (accepted) {
      const auto elides_read = [&] {
        const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(flow));
        return !std::get<DefinitionElisions>(PlanDefinitionElisions(flow, demand)).statements.empty();
      };
      test::Check(!elides_read());
      original.exception_stages.clear();
      IndexOriginalEvaluationDemand(flow);
      Verify(fixture);
      test::Check(elides_read());
    }
  }
}
void ThrowingActionStageDemand() {
  enum class Port { kMatched, kOtherHandler, kMissing };
  // An ordinary intrinsic and a folded read region each supply a physical
  // action that must outlive the stage, independently of the save itself.
  for (const auto kind : std::initializer_list<std::optional<OriginalReadKind>>{
           std::nullopt, OriginalReadKind::kModule, OriginalReadKind::kCapture}) {
    for (const auto port : {Port::kMatched, Port::kOtherHandler, Port::kMissing}) {
      Fixture fixture(1, false);
      auto& original = fixture.original;
      auto& flow = fixture.flow;
      const auto& stage = original.exception_stages.front();
      const auto operation = stage.operation;
      const auto action = *flow.original_actions[operation.value];
      const ExprId expression{static_cast<std::uint32_t>(flow.expressions.size())};
      flow.expressions.push_back(action.before);
      flow.events[action.before.value].expression = expression;
      flow.events[action.before.value].discarded = DiscardedId{0};
      flow.discarded.push_back({StmtId{0}, ExpressionEvaluation::kInert});
      if (!kind) {
        original.operations[operation.value].intrinsic_expression = expression;
        auto& intrinsic = flow.original_actions[operation.value];
        if (port == Port::kMissing) intrinsic.reset();
        if (port == Port::kOtherHandler) intrinsic->exceptions.thrown = *action.normal;
      } else {
        const analysis::WorkBlockId commit{static_cast<std::uint32_t>(original.phases.size())};
        auto& phase = original.phases.emplace_back();
        phase.operation = operation;
        phase.phase = analysis::ExceptionPhase::kCommit;
        original.action_regions.push_back({expression, operation, operation, operation, {}, commit, *kind});
        original.action_region_members.resize(original.operations.size());
        original.action_region_members[operation.value] = OriginalActionRegionId{0};
        flow.original_regions.resize(original.action_regions.size());
        flow.original_actions[operation.value].reset();
        if (port != Port::kMissing) {
          flow.original_regions.front() = FlowAction{action.before, *action.normal, action.exceptions};
          if (port == Port::kOtherHandler) flow.original_regions.front()->exceptions.thrown = *action.normal;
        }
      }
      bool accepted = false;
      try {
        Verify(fixture);
        accepted = true;
      } catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
      test::Check(accepted == (port == Port::kMatched));
      if (!accepted) continue;
      const auto elides_read = [&] {
        const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(flow));
        return !std::get<DefinitionElisions>(PlanDefinitionElisions(flow, demand)).statements.empty();
      };
      test::Check(!elides_read());
      original.exception_stages.clear();
      IndexOriginalEvaluationDemand(flow);
      Verify(fixture);
      test::Check(elides_read());
    }
  }
}
void ResourceOnlyStageExclusion() {
  enum class Route { kExcluded, kMissing, kSharedRealThrow };
  for (const auto route : {Route::kExcluded, Route::kMissing, Route::kSharedRealThrow}) {
    Fixture fixture(1, false);
    auto& flow = fixture.flow;
    auto& original = fixture.original;
    flow.original_actions[1].reset();
    if (route != Route::kMissing)
      flow.original_exceptions.front() = FlowExcludedResourceFailure{};
    if (route == Route::kSharedRealThrow) {
      auto stage = original.exception_stages.front();
      stage.operation = stage.entry.value();
      stage.edge = analysis::EdgeId{1};
      original.exception_stages.push_back(stage);
      original.edges.push_back({analysis::WorkBlockId{0}, stage.handler, analysis::FlowEdgeKind::kException, 0});
      original.exceptional_exits.push_back({stage.operation, {}, analysis::LanguageEffect::kNone, {}});
      flow.original_exceptions.push_back(FlowOriginalException{FlowPoint{0}, flow.terminal});
      flow.original_actions[0] = FlowOriginalAction{FlowPoint{0}, FlowPoint{1}, {flow.terminal, {}}};
    }
    // The real throw precedes the save. It cannot share the resource-only
    // route's exemption even though both coverage rows name the same write.
    bool accepted = false;
    try { Verify(fixture); accepted = true; }
    catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(accepted == (route == Route::kExcluded));
  }
}
void IteratorCloseResult() {
  enum class Change {
    kNone, kExcluded, kUnknown, kMissingPort, kWrongHandler, kBeforeWrite,
    kOrdinaryStep, kExcludedWithEarlierThrow, kTwoArrivals, kEarlierArrival, kUnmodeledArrival, kDirectFailure,
  };
  for (const auto change : {Change::kNone, Change::kMissingPort, Change::kWrongHandler,
                            Change::kBeforeWrite, Change::kOrdinaryStep, Change::kExcluded,
                            Change::kUnknown, Change::kExcludedWithEarlierThrow,
                            Change::kTwoArrivals, Change::kEarlierArrival, Change::kUnmodeledArrival,
                            Change::kDirectFailure}) {
    Fixture fixture(1, false);
    auto& flow = fixture.flow;
    auto& original = fixture.original;
    original.iterations.Emplace();
    const auto handler = original.exception_stages.front().handler;
    original.exceptional_exits.front().handler = analysis::ValueHandler{{}, handler};
    flow.original_actions[1].reset();
    flow.original_exceptions.front() = FlowIterationException{
        IteratorProtocolId{0}, 0, FlowPoint{3}, flow.terminal, FlowIterationFailureKind::kPrivate};
    auto& route = std::get<FlowIterationException>(*flow.original_exceptions.front());
    std::vector<FlowCloseFailureArrival> close_failures;
    switch (change) {
      case Change::kNone: break;
      case Change::kExcluded: flow.original_exceptions.front() = FlowExcludedCloseFailure{}; break;
      case Change::kUnknown: flow.original_exceptions.front().reset(); break;
      case Change::kMissingPort: route.before.reset(); break;
      case Change::kWrongHandler: route.thrown = FlowPoint{5}; break;
      case Change::kBeforeWrite: route.before = FlowPoint{1}; break;
      case Change::kOrdinaryStep: route.kind = FlowIterationFailureKind::kStep; break;
      case Change::kDirectFailure:
        flow.original_exceptions.front().reset();
        close_failures = {{0, FlowPoint{3}}, {0, FlowPoint{4}}};
        break;
      case Change::kTwoArrivals:
      case Change::kEarlierArrival:
      case Change::kUnmodeledArrival: {
        route.before.reset();
        const auto first = change == Change::kUnmodeledArrival ? std::optional<FlowPoint>{} :
            std::optional{FlowPoint{change == Change::kEarlierArrival ? 1U : 3U}};
        close_failures = {{0, first}, {0, FlowPoint{4}}};
        break;
      }
      case Change::kExcludedWithEarlierThrow: {
        flow.original_exceptions.front() = FlowExcludedCloseFailure{};
        // A second exception at the same handler still needs the saved result.
        // It cannot borrow an exclusion from an earlier coverage row.
        auto stage = original.exception_stages.front();
        stage.operation = stage.entry.value();
        stage.edge = analysis::EdgeId{1};
        original.exception_stages.push_back(stage);
        original.edges.push_back({analysis::WorkBlockId{0}, handler, analysis::FlowEdgeKind::kException, 0});
        original.exceptional_exits.push_back({stage.operation, {}, analysis::LanguageEffect::kNone,
            analysis::ValueHandler{{}, handler}});
        flow.original_exceptions.push_back(FlowOriginalException{FlowPoint{0}, flow.terminal});
        flow.original_actions[0] = FlowOriginalAction{FlowPoint{0}, FlowPoint{1}, {flow.terminal, {}}};
        break;
      }
    }
    bool recovered = false;
    try { Verify(fixture, close_failures); recovered = true; }
    catch (TreeStructureError error) { test::Check(error == TreeStructureError::kOwnership); }
    test::Check(recovered == (change == Change::kNone || change == Change::kExcluded ||
        change == Change::kTwoArrivals || change == Change::kDirectFailure));
  }
}
void Refusals() {
  for (unsigned mutation = 0; mutation < 9; ++mutation) {
    Fixture fixture(1, false);
    switch (mutation) {
      case 0: fixture.flow.original_results[0].reset(); break;
      case 1: fixture.Link(1, 3); break; // Skip the write.
      case 2: fixture.Link(2, 2); break; // Repeat only the write.
      case 3: fixture.Link(1, 1); break; // May never reach the write.
      case 4: fixture.flow.bindings[0].exposure = FlowBindingExposure::kObservable; break;
      case 5: std::get<OriginalResultDefinition>(fixture.original.definitions.Find(ExprId{1})->origin).value = analysis::ValueId{1}; break;
      case 6: fixture.flow.original_actions[1]->exceptions.thrown = FlowPoint{4}; break;
      case 7: fixture.flow.definitions[0].point = FlowPoint{0}; break;
      case 8: std::get<analysis::OpResult>(fixture.original.values[0].origin).commit.reset(); break;
    }
    bool rejected = false;
    try { Verify(fixture); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected);
  }
  Fixture overwritten(1, true);
  overwritten.flow.definitions.push_back({FlowPoint{2}, SymbolId{0}, FlowDefinitionKind::kAssignment});
  overwritten.flow.events[2].definition = FlowDefinitionId{1};
  bool rejected = false;
  try { Verify(overwritten); }
  catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  test::Check(rejected);
}
}  // namespace
int main() {
  ShadowedPrefix(false);
  ShadowedPrefix(true);
  Refusals();
  ConservativeCompletion();
  RelayedResult();
  SharedResult();
  EquivalentResultReads();
  EquivalentResultLiterals();
  ProjectedSavedReads();
  EquivalentReceiverSnapshots();
  RetainedWrites();
  RetainedBeforeSnapshots();
  ComposedPrefixSnapshots();
  InitializedGuardExclusion();
  ThrowingActionStageDemand();
  ResourceOnlyStageExclusion();
  IteratorCloseResult();
  for (bool coincident : {false, true}) for (bool loop : {false, true}) for (bool reverse : {false, true}) {
    for (auto count : {1U, 200U, 201U, 400U, 800U}) {
      Fixture fixture(count, coincident);
      if (loop) fixture.Link(count * 6 - 1, 0);
      if (reverse) fixture.ReversePoints();
      Verify(fixture);
    }
  }
}
