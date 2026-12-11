// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/exception_result_stages.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/flow_definition_index.h"
#include "../../../src/source/flow_definitions.h"
#include "../../../src/source/for_of_evaluation_plan.h"
#include "../../../src/source/result_stage_expressions.h"
#include "../../../src/source/expression_copies.h"
#include "../../../src/source/phase_corridor.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class Repeat { kNone, kReinitialize, kStale };
void EmitStages(const ExceptionResultStageIndex& index, std::uint32_t slots, TreeCheckBudget& budget,
    bool mutations = false) {
  ExpressionForest forest;
  forest.origins.push_back(EntryOrigin{});
  for (std::uint32_t i = 0; i < slots; ++i) {
    forest.bindings.catch_slots.push_back(SymbolId{i});
    forest.bindings.symbols.push_back(CatchSlotBinding{CatchSlotId{i}});
  }
  forest.bindings.symbols.push_back(ParameterBinding{0});
  // Caller admits raw syntax and all additional normal-save nodes before
  // construction; no vector growth is hidden in the emitting operation.
  forest.expressions.reserve(1 + index.producers.size() + index.writes.size());
  forest.expressions.push_back({SymbolExpr{SymbolId{slots}}, TreeOriginId{0}});
  for (std::size_t i = 0; i < index.producers.size(); ++i)
    forest.expressions.push_back({CallExpr{ExprId{0}, {0, 0}, CallReference::kValue}, TreeOriginId{0}});
  ResultStageExpressions emitter(index, forest, budget);
  if (mutations && !index.writes.empty()) {
    const auto producer = *index.writes.front().producer;
    const auto before = forest.expressions.size();
    bool rejected = false;
    try { (void)emitter.Emit(producer, ExprId{producer.value + 1}, TreeOriginId{0}, ResultStageUse::kReference, budget); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected && forest.expressions.size() == before);
    rejected = false;
    try { (void)emitter.Finish(budget); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected);
    const auto symbol = forest.bindings.catch_slots[index.writes.front().slot.value];
    const auto saved = forest.bindings.symbols[symbol.value];
    forest.bindings.symbols[symbol.value] = ParameterBinding{0};
    rejected = false;
    try { (void)emitter.Emit(producer, ExprId{producer.value + 1}, TreeOriginId{0}, ResultStageUse::kValue, budget); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected && forest.expressions.size() == before);
    forest.bindings.symbols[symbol.value] = saved;
    ExpressionForest cramped = forest;
    // Fill every already admitted slot; Emit must not grow this vector.
    cramped.expressions.resize(cramped.expressions.capacity(), cramped.expressions.front());
    ResultStageExpressions no_capacity(index, cramped, budget);
    rejected = false;
    try { (void)no_capacity.Emit(producer, ExprId{producer.value + 1}, TreeOriginId{0}, ResultStageUse::kValue, budget); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kResourceLimit; }
    test::Check(rejected);
  }
  for (std::size_t i = 0; i < index.producers.size(); ++i) {
    const OpId producer{static_cast<std::uint32_t>(i)};
    const ExprId raw{producer.value + 1}; const auto range = index.producers[i];
    auto result = emitter.Emit(producer, raw, TreeOriginId{0}, ResultStageUse::kValue, budget);
    for (std::size_t j = range.count; j; --j) {
      const auto& assignment = std::get<AssignmentExpr>(forest.expressions[result.value].expression);
      test::Check(std::get<SymbolTarget>(assignment.target).symbol ==
          forest.bindings.catch_slots[index.writes[range.first + j - 1].slot.value]);
      result = assignment.value;
    }
    test::Check(result == raw && std::holds_alternative<CallExpr>(forest.expressions[raw.value].expression));
    if (range.count && mutations) {
      bool rejected = false;
      try { (void)emitter.Emit(producer, raw, TreeOriginId{0}, ResultStageUse::kValue, budget); }
      catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
      test::Check(rejected);
    } else if (!range.count) test::Check(emitter.Emit(producer, raw, TreeOriginId{0}, ResultStageUse::kReference, budget) == raw);
  }
  const auto assignments = emitter.Finish(budget);
  test::Check(assignments.size() == index.writes.size());
  for (std::size_t i = 0; i < assignments.size(); ++i) {
    const auto& assignment = std::get<AssignmentExpr>(forest.expressions[assignments[i].value].expression);
    test::Check(std::get<SymbolTarget>(assignment.target).symbol == forest.bindings.catch_slots[index.writes[i].slot.value]);
  }
}
void GroupedCopies(const ValueProgram& graph, EvaluationPlan plan, const ExceptionResultStageIndex& index) {
  // Identity prefix groups are semantically the original per-throw saves. This
  // construction test exercises mixed ownership, including an entirely empty
  // group, without requiring the optimizing grouper to choose these groups.
  const auto slots = index.saved_slots.size();
  plan.exception_emission.bundles.resize(plan.phis->bundles.size());
  for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
    const auto& bundle = plan.phis->bundles[b];
    const auto& placement = std::get<ThrowCopies>(plan.exceptions->placements[b]);
    const auto first = static_cast<std::uint32_t>(plan.exception_emission.assignments.size());
    for (std::uint32_t i = 0; i < bundle.count; ++i)
      plan.exception_emission.assignments.push_back({*plan.exceptions->staging[bundle.first + i],
          plan.phis->copies[bundle.first + i].source});
    plan.exception_emission.bundles[b] = static_cast<std::uint32_t>(b);
    plan.exception_emission.groups.push_back({placement.operation, placement.operation, placement.handler,
        static_cast<std::uint32_t>(b), first, bundle.count});
  }
  ExpressionForest forest;
  forest.origins.reserve(plan.phis->bundles.size());
  forest.throws.reserve(plan.phis->bundles.size());
  forest.throw_assignments.reserve(plan.phis->copies.size());
  for (std::size_t i = 0; i < slots; ++i) {
    forest.bindings.catch_slots.push_back(SymbolId{static_cast<std::uint32_t>(i)});
    forest.bindings.symbols.push_back(CatchSlotBinding{CatchSlotId{static_cast<std::uint32_t>(i)}});
  }
  for (std::uint32_t i = 0; i < 2; ++i) {
    forest.bindings.values.push_back(SymbolId{static_cast<std::uint32_t>(slots) + i});
    forest.bindings.symbols.push_back(ParameterBinding{i});
  }
  auto available = SemanticBudget{}.bytes;
  const auto copied = AppendCopyExpressions(graph, plan, forest, FunctionOwnerId{0}, CallableKind::kFunction,
      available, kDefaultSemanticWork, {}, &index);
  test::Check(SemanticBudget{}.bytes - available == forest.expressions.capacity() * sizeof(ExprNode));
  test::Check(std::holds_alternative<std::uint64_t>(copied));
  const auto retained = std::count(index.saved_slots.begin(), index.saved_slots.end(), 0);
  test::Check(forest.throw_assignments.size() == retained * plan.phis->bundles.size());
  test::Check(forest.throws.size() == (retained ? plan.phis->bundles.size() : 0));
  test::Check(forest.origins.size() == (retained ? plan.phis->bundles.size() : 0));
  for (const auto root : forest.throw_assignments) {
    const auto& assignment = std::get<AssignmentExpr>(forest.expressions[root.value].expression);
    const auto slot = std::get<CatchSlotBinding>(forest.bindings.symbols[std::get<SymbolTarget>(assignment.target).symbol.value]).slot;
    test::Check(!index.saved_slots[slot.value]);
  }
}
struct StageWork { std::uint64_t build, index, emit, prefix; };
StageWork ResultStages(std::uint32_t slots, bool reverse, bool competing, Repeat repeat = Repeat::kNone) {
  // Two result commits followed by two calls. A later demand for the new
  // result does not justify overwriting an earlier demand for the old result.
  constexpr std::uint32_t kBlocks = 9, kOperations = 4;
  const auto op = [&](std::uint32_t id) { return OpId{reverse ? kOperations - id - 1 : id}; };
  const auto block = [&](std::uint32_t id) { return WorkBlockId{reverse ? kBlocks - id - 1 : id}; };
  ValueProgram graph;
  graph.blocks.resize(kBlocks); graph.phases.resize(kBlocks); graph.ops.resize(kOperations);
  for (std::uint32_t i = 0; i < kOperations; ++i) {
    graph.ops[op(i).value].block = block(i * 2);
    graph.phases[block(i * 2).value].phase = ExceptionPhase::kBefore;
    graph.phases[block(i * 2).value].operation = op(i);
    graph.phases[block(i * 2 + 1).value].phase = ExceptionPhase::kCommit;
    graph.phases[block(i * 2 + 1).value].operation = op(i);
  }
  graph.phases[block(8).value].phase = ExceptionPhase::kCatch;
  for (std::uint32_t i = 0; i < 2; ++i) {
    graph.values.push_back({OpResult{op(i), block(i * 2 + 1)}, ValueKinds::Language(), {}});
    graph.ops[op(i).value].result = ValueId{i};
  }
  for (std::uint32_t i = 0; i < 7; ++i)
    graph.edges.push_back({block(i), block(i + 1), FlowEdgeKind::kFallthrough, 0});
  if (repeat != Repeat::kNone)
    graph.edges.push_back({block(7), block(repeat == Repeat::kReinitialize ? 0 : 2), FlowEdgeKind::kFallthrough, 0});
  EvaluationPlan plan; plan.phis.emplace(); plan.exceptions.emplace();
  plan.exceptions->slots.resize(slots);
  for (std::uint32_t i = 1; i < kOperations; ++i) {
    const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
    graph.edges.push_back({block(i * 2), block(8), FlowEdgeKind::kException, 0});
    graph.exceptional_exits.push_back({op(i), {}, LanguageEffect::kNone, {}});
    plan.phis->bundles.push_back({edge, (i - 1) * slots, slots, {}, {}});
    plan.exceptions->placements.push_back(ThrowCopies{edge, op(i), block(8)});
    for (std::uint32_t slot = 0; slot < slots; ++slot) {
      const bool old = i == 1 || (competing && slot == 0 && i == 2);
      plan.phis->copies.push_back({ValueId{slot}, ValueId{old ? 0U : 1U}});
      plan.exceptions->staging.push_back(CatchSlotId{slot});
    }
  }
  plan.phis->projection.resize(plan.phis->copies.size(), PhiCopyUse::kRetained);
  TreeCheckBudget budget({});
  const auto stages = BuildExceptionResultStages(graph, plan, block(0), budget);
  test::Check(stages.slots.size() == slots);
  test::Check(stages.writes.size() == (repeat == Repeat::kStale ? 0 : 2 * (slots - competing)));
  for (std::uint32_t slot = 0; slot < slots; ++slot)
    test::Check(stages.slots[slot] == ((competing && slot == 0) || repeat == Repeat::kStale ?
        ExceptionResultStageStatus::kUnproven : ExceptionResultStageStatus::kProven));
  for (const auto& write : stages.writes) {
    test::Check(write.producer == op(write.value.value));
    test::Check(write.commit == block(write.value.value * 2 + 1));
  }
  TreeCheckBudget prefix_budget({});
  const auto prefix = BuildExceptionPrefixSnapshots(graph, plan, block(0), stages, prefix_budget);
  const auto remaining = std::count(stages.slots.begin(), stages.slots.end(), ExceptionResultStageStatus::kUnproven);
  for (const auto& cell : prefix.remaining.cells)
    test::Check(stages.slots[cell.slot.value] != ExceptionResultStageStatus::kProven);
  for (std::uint32_t i = 1; i < kOperations; ++i) {
    const auto id = prefix.remaining.operations[op(i).value];
    test::Check(id && prefix.remaining.snapshots[id->value].count == remaining);
  }
  TreeCheckBudget exact_prefix({prefix_budget.Bytes(), prefix_budget.Work()});
  (void)BuildExceptionPrefixSnapshots(graph, plan, block(0), stages, exact_prefix);
  for (bool work : {false, true}) {
    bool rejected = false;
    try {
      TreeCheckBudget short_budget({prefix_budget.Bytes() - !work, prefix_budget.Work() - work});
      (void)BuildExceptionPrefixSnapshots(graph, plan, block(0), stages, short_budget);
    } catch (TreeStructureError error) {
      rejected = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit);
    }
    test::Check(rejected);
  }
  PhaseBudget original_budget({}); PhaseCorridors original(graph, plan, original_budget);
  test::Check(!original.SameCatch(op(1), op(3)) && original.HasCatchCopies(op(1)));
  {
    auto consumed = plan;
    std::fill(consumed.phis->projection.begin(), consumed.phis->projection.end(), PhiCopyUse::kIdentity);
    PhaseBudget consumed_budget({});
    PhaseCorridors unstaged(graph, consumed, consumed_budget);
    test::Check(!unstaged.HasCatchCopies(op(1)) && unstaged.SameCatch(op(1), op(3)));
    const auto live = consumed_budget.ActiveBytes();
    test::Check(live < original_budget.ActiveBytes() && live < consumed_budget.Cost().bytes);
    // The result still owns its coordinates and exits while another proof
    // uses storage freed by the finished traversal.
    const auto peak = consumed_budget.Cost().bytes;
    consumed_budget.Charge(peak - live, 0);
    test::Check(unstaged.SameDispatch(op(1), op(3)) && consumed_budget.ActiveBytes() == peak &&
        consumed_budget.Cost().bytes == peak);
  }
  PhaseBudget corridor_budget({}); PhaseCorridors corridors(graph, plan, corridor_budget, stages, block(0));
  test::Check(corridors.SameCatch(op(1), op(3)) == !remaining);
  test::Check(corridors.HasCatchCopies(op(1)) == (remaining != 0));
  const auto cost = corridor_budget.Cost();
  PhaseBudget exact_corridor({cost.bytes, cost.work});
  PhaseCorridors exact_corridors(graph, plan, exact_corridor, stages, block(0));
  for (bool work : {false, true}) {
    bool rejected = false;
    try {
      PhaseBudget short_budget({cost.bytes - !work, cost.work - work});
      PhaseCorridors short_corridor(graph, plan, short_budget, stages, block(0));
    } catch (EvaluationError error) {
      rejected = error == (work ? EvaluationError::kWorkLimit : EvaluationError::kResourceLimit);
    }
    test::Check(rejected);
  }
  // Even an empty prefix never equates distinct handler dispatches.
  graph.exceptional_exits[0].handler = ValueHandler{};
  test::Check(!corridors.SameCatch(op(1), op(3)));
  graph.exceptional_exits[0].handler.reset();
  if (!reverse && !competing && repeat == Repeat::kNone)
    std::cout << "prefix " << slots << " work " << prefix_budget.Work() << " bytes " << prefix_budget.Bytes() << '\n';
  TreeCheckBudget index_budget({});
  const auto index = IndexExceptionResultStages(graph, plan, block(0), stages, index_budget);
  GroupedCopies(graph, plan, index);
  TreeCheckBudget emission_budget({}); EmitStages(index, slots, emission_budget);
  TreeCheckBudget exact_emission({emission_budget.Bytes(), emission_budget.Work()}); EmitStages(index, slots, exact_emission);
  TreeCheckBudget mutations({}); EmitStages(index, slots, mutations, true);
  for (bool work : {false, true}) {
    if (!emission_budget.Bytes() && !work) continue;
    bool rejected = false;
    try {
      TreeCheckBudget short_budget({emission_budget.Bytes() - !work, emission_budget.Work() - work});
      EmitStages(index, slots, short_budget);
    } catch (TreeStructureError error) {
      rejected = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit);
    }
    test::Check(rejected);
  }
  if (!reverse && !competing && repeat == Repeat::kNone)
    std::cout << "emit " << slots << " work " << emission_budget.Work() << " bytes " << emission_budget.Bytes() << '\n';
  test::Check(index.producers.size() == graph.ops.size() && index.copies.size() == plan.phis->copies.size());
  test::Check(index.writes.size() == stages.writes.size());
  std::size_t owned = 0;
  for (std::size_t i = 0; i < index.producers.size(); ++i) {
    const auto range = index.producers[i]; owned += range.count;
    for (std::size_t j = 0; j < range.count; ++j)
      test::Check(index.writes[range.first + j].producer == OpId{static_cast<std::uint32_t>(i)});
  }
  test::Check(owned == index.writes.size());
  for (std::size_t i = 0; i < index.copies.size(); ++i) {
    const auto slot = *plan.exceptions->staging[i];
    test::Check(index.copies[i].has_value() == (stages.slots[slot.value] == ExceptionResultStageStatus::kProven));
    if (const auto id = index.copies[i]) {
      const auto& write = index.writes[id->value];
      test::Check(write.slot == slot && write.value == std::get<ValueId>(plan.phis->copies[i].source));
      // Both later throws refer to the SAME physical successful assignment.
      if (i >= slots * 2) test::Check(index.copies[i] == index.copies[i - slots]);
    }
  }
  auto reordered_stages = stages;
  std::reverse(reordered_stages.writes.begin(), reordered_stages.writes.end());
  TreeCheckBudget reordered_index_budget({});
  const auto reordered_index = IndexExceptionResultStages(graph, plan, block(0), reordered_stages, reordered_index_budget);
  test::Check(index.copies == reordered_index.copies);
  for (std::size_t i = 0; i < index.writes.size(); ++i) {
    const auto& a = index.writes[i]; const auto& b = reordered_index.writes[i];
    test::Check(a.slot == b.slot && a.value == b.value && a.producer == b.producer && a.commit == b.commit);
  }
  TreeCheckBudget exact_index({index_budget.Bytes(), index_budget.Work()});
  (void)IndexExceptionResultStages(graph, plan, block(0), stages, exact_index);
  for (bool work : {false, true}) {
    bool rejected = false;
    try {
      TreeCheckBudget short_budget({index_budget.Bytes() - !work, index_budget.Work() - work});
      (void)IndexExceptionResultStages(graph, plan, block(0), stages, short_budget);
    } catch (TreeStructureError error) {
      rejected = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit);
    }
    test::Check(rejected);
  }
  if (!reverse && !competing && repeat == Repeat::kNone)
    std::cout << "index " << slots << " work " << index_budget.Work() << " bytes " << index_budget.Bytes() << '\n';
  TreeCheckBudget verification({});
  VerifyExceptionResultStages(graph, plan, block(0), stages, verification);
  TreeCheckBudget exact_verification({verification.Bytes(), verification.Work()});
  VerifyExceptionResultStages(graph, plan, block(0), stages, exact_verification);
  for (const bool work : {false, true}) {
    bool rejected = false;
    try {
      TreeCheckBudget short_budget({verification.Bytes() - !work, verification.Work() - work});
      VerifyExceptionResultStages(graph, plan, block(0), stages, short_budget);
    } catch (TreeStructureError error) {
      rejected = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit);
    }
    test::Check(rejected);
  }
  const auto reject = [&](const ExceptionResultStages& changed) {
    bool rejected = false;
    try {
      TreeCheckBudget checks({}); VerifyExceptionResultStages(graph, plan, block(0), changed, checks);
    } catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected);
    rejected = false;
    try { TreeCheckBudget checks({}); (void)IndexExceptionResultStages(graph, plan, block(0), changed, checks); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected);
    rejected = false;
    try { TreeCheckBudget checks({}); (void)BuildExceptionPrefixSnapshots(graph, plan, block(0), changed, checks); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected);
  };
  auto changed = stages; ++changed.revision.value; reject(changed);
  changed = stages; ++changed.cfg_revision.value; reject(changed);
  changed = stages; changed.entry = block(1); reject(changed);
  changed = stages; changed.slots.pop_back(); reject(changed);
  if (!stages.writes.empty()) {
    changed = stages; changed.writes.clear(); reject(changed);
    changed = stages; changed.writes.erase(changed.writes.begin()); reject(changed);
    PhaseBudget failed_budget({}); bool catch_state = false;
    try { PhaseCorridors rejected(graph, plan, failed_budget, changed, block(0)); }
    catch (EvaluationError error) { catch_state = error == EvaluationError::kCatchState; }
    test::Check(catch_state && failed_budget.Cost().work > original_budget.Cost().work);

    changed = stages; changed.writes.push_back(changed.writes.front()); reject(changed);
    changed = stages; changed.writes.front().commit = graph.ops[changed.writes.front().producer->value].block; reject(changed);
    changed = stages; changed.writes.front().value = ValueId{1 - changed.writes.front().value.value}; reject(changed);
    changed = stages; changed.writes.front().slot = CatchSlotId{slots}; reject(changed);
    changed = stages; changed.slots[changed.writes.front().slot.value] = ExceptionResultStageStatus::kUnproven; reject(changed);
    // Omitting all writes for a slot is safe only when its proof is withdrawn.
    const auto withdrawn = changed.writes.front().slot;
    std::erase_if(changed.writes, [&](const auto& write) { return write.slot == withdrawn; });
    TreeCheckBudget conservative({}); VerifyExceptionResultStages(graph, plan, block(0), changed, conservative);
    changed = stages; std::reverse(changed.writes.begin(), changed.writes.end());
    TreeCheckBudget reordered({}); VerifyExceptionResultStages(graph, plan, block(0), changed, reordered);
  } else {
    changed = stages; changed.slots[0] = ExceptionResultStageStatus::kProven; reject(changed);
  }
  if (!reverse && !competing && repeat == Repeat::kNone)
    std::cout << "verify " << slots << " work " << verification.Work() << " bytes " << verification.Bytes() << "\n";
  TreeCheckBudget exact({budget.Bytes(), budget.Work()});
  (void)BuildExceptionResultStages(graph, plan, block(0), exact);
  for (const bool work : {false, true}) {
    bool rejected = false;
    try {
      TreeCheckBudget short_budget({budget.Bytes() - !work, budget.Work() - work});
      (void)BuildExceptionResultStages(graph, plan, block(0), short_budget);
    } catch (TreeStructureError error) {
      rejected = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit);
    }
    test::Check(rejected);
  }
  // A transport alias must resolve to the same original commit and write.
  graph.values.push_back(graph.values[1]);
  plan.aliases = {ValueId{0}, ValueId{1}, ValueId{1}};
  const auto old_source = plan.phis->copies.back().source;
  plan.phis->copies.back().source = ValueId{2};
  TreeCheckBudget alias_budget({});
  const auto aliased = IndexExceptionResultStages(graph, plan, block(0), stages, alias_budget);
  test::Check(aliased.copies == index.copies);
  plan.phis->copies.back().source = old_source;
  plan.aliases.clear(); graph.values.pop_back();
  // A value demanded before its first successful commit is never initialized
  // by the exceptional path of that producer.
  plan.phis->copies[0].source = ValueId{1};
  TreeCheckBudget missing_budget({});
  const auto missing = BuildExceptionResultStages(graph, plan, block(0), missing_budget);
  test::Check(missing.slots[0] == ExceptionResultStageStatus::kUnproven);
  plan.phis->copies[0].source = SpecialValue::kUndefined;
  TreeCheckBudget literal_budget({});
  const auto literal = BuildExceptionResultStages(graph, plan, block(0), literal_budget);
  test::Check(literal.slots[0] == ExceptionResultStageStatus::kUnproven);
  TreeCheckBudget literal_index_budget({});
  const auto literal_index = IndexExceptionResultStages(graph, plan, block(0), literal, literal_index_budget);
  for (std::size_t i = 0; i < literal_index.copies.size(); i += slots)
    test::Check(!literal_index.copies[i]);
  // Consumed/ordinary copies have no staging slot, hence no normal write.
  for (std::size_t i = 0; i < plan.exceptions->staging.size(); i += slots)
    plan.exceptions->staging[i].reset();
  TreeCheckBudget absent_budget({});
  const auto absent = BuildExceptionResultStages(graph, plan, block(0), absent_budget);
  test::Check(absent.slots[0] == ExceptionResultStageStatus::kNoDemand);
  const auto absent_index = IndexExceptionResultStages(graph, plan, block(0), absent, absent_budget);
  for (std::size_t i = 0; i < absent_index.copies.size(); i += slots) test::Check(!absent_index.copies[i]);
  return {budget.Work(), index_budget.Work(), emission_budget.Work(), prefix_budget.Work()};
}
void IteratorResultStageBoundary() {
  // Both values reach the throwing call. Slot 0 reaches it through a phi
  // alias that resolves to an iterator-owned commit with no source expression.
  // Slot 1 holds an ordinary result and can still use a normal save.
  const WorkBlockId entry{0}, raised{4}, handler{5};
  const OpId native{0}, ordinary{1}, call{2};
  ValueProgram graph;
  graph.blocks.resize(6);
  graph.phases.resize(6);
  graph.ops.resize(3);
  for (std::uint32_t i = 0; i < 3; ++i) {
    const OpId op{i};
    const WorkBlockId before{i * 2};
    graph.ops[i].block = before;
    graph.phases[before.value].phase = ExceptionPhase::kBefore;
    graph.phases[before.value].operation = op;
    if (op == call) continue;
    const WorkBlockId commit{before.value + 1};
    graph.phases[commit.value].phase = ExceptionPhase::kCommit;
    graph.phases[commit.value].operation = op;
    graph.ops[i].result = ValueId{i};
    graph.values.push_back({OpResult{op, commit}, ValueKinds::Language(), {}});
  }
  graph.values.push_back({PhiDefinition{raised}, ValueKinds::Language(), {}});
  graph.phases[handler.value].phase = ExceptionPhase::kCatch;
  for (std::uint32_t i = entry.value; i < raised.value; ++i)
    graph.edges.push_back({WorkBlockId{i}, WorkBlockId{i + 1}, FlowEdgeKind::kFallthrough, 0});
  const EdgeId exceptional{static_cast<std::uint32_t>(graph.edges.size())};
  graph.edges.push_back({raised, handler, FlowEdgeKind::kException, 0});
  graph.exceptional_exits.push_back({call, {}, LanguageEffect::kNone, {}});

  EvaluationPlan plan;
  plan.operations.resize(graph.ops.size());
  plan.aliases = {ValueId{0}, ValueId{1}, ValueId{0}};
  plan.phis.emplace();
  plan.phis->bundles.push_back({exceptional, 0, 2, {}, {}});
  plan.phis->copies = {{ValueId{0}, ValueId{2}}, {ValueId{1}, ValueId{1}}};
  plan.phis->projection.resize(2, PhiCopyUse::kRetained);
  plan.exceptions.emplace();
  plan.exceptions->slots.resize(2);
  plan.exceptions->staging = {CatchSlotId{0}, CatchSlotId{1}};
  plan.exceptions->placements.push_back(ThrowCopies{exceptional, call, handler});

  TreeCheckBudget ordinary_budget({});
  const auto original = BuildExceptionResultStages(graph, plan, entry, ordinary_budget);
  test::Check(original.writes.size() == 2);
  const auto check = [&] {
    TreeCheckBudget budget({});
    const auto saved = BuildExceptionResultStages(graph, plan, entry, budget);
    test::Check(saved.slots[0] == ExceptionResultStageStatus::kUnproven);
    test::Check(saved.slots[1] == ExceptionResultStageStatus::kProven);
    test::Check(saved.writes.size() == 1 && saved.writes.front().producer == ordinary);
    const auto prefix = BuildExceptionPrefixSnapshots(graph, plan, entry, saved, budget);
    const auto before = prefix.remaining.operations[call.value];
    test::Check(before.has_value());
    const auto range = prefix.remaining.snapshots[before->value];
    test::Check(range.count == 1);
    const auto& remaining = prefix.remaining.cells[range.first];
    test::Check(remaining.slot == CatchSlotId{0} && remaining.source == ValueOperand{ValueId{0}});
    const auto index = IndexExceptionResultStages(graph, plan, entry, saved, budget);
    test::Check(!index.copies[0] && index.copies[1].has_value());

    bool refused = false;
    try { VerifyExceptionResultStages(graph, plan, entry, original, budget); }
    catch (TreeStructureError error) { refused = error == TreeStructureError::kOwnership; }
    test::Check(refused);
  };
  auto iteration = std::make_shared<ForOfEvaluationPlan>();
  iteration->operations.resize(graph.ops.size());
  plan.for_of = iteration;
  plan.operations[native.value].kind = EvaluationKind::kForOfEvent;
  for (const auto role : {ForOfRole::kClose, ForOfRole::kTransport, ForOfRole::kAcquisition}) {
    iteration->operations[native.value] = ForOfMember{IteratorProtocolId{0}, role};
    check();
  }
  plan.for_of.reset();
  auto enumeration = std::make_shared<ForInPlan>();
  plan.for_in = enumeration;
  enumeration->operations.resize(graph.ops.size());
  plan.operations[native.value].kind = EvaluationKind::kForInEvent;
  for (const auto role : {ForInRole::kEnumerator, ForInRole::kNextResult}) {
    enumeration->operations[native.value] = ForInMember{0, role};
    check();
  }
}
void CorridorLinks() {
  enum class Boundary { kNone, kCopy, kLaterEmptyCopy, kThrowEntry, kCatch, kCycle };
  for (const std::uint32_t count : {3U, 200U, 201U, 400U, 800U})
    for (const auto boundary : {Boundary::kNone, Boundary::kCopy, Boundary::kLaterEmptyCopy,
           Boundary::kThrowEntry, Boundary::kCatch, Boundary::kCycle}) {
      ValueProgram graph;
      graph.blocks.resize(count);
      graph.ops.resize(count);
      graph.phases.resize(count);
      // The first original fallthrough is ordinal 1. Its preceding throw
      // targets a different block and must not be taken as the successor.
      for (std::uint32_t b = 0; b < count; ++b) {
        const WorkBlockId source{b};
        const EdgeId first{static_cast<std::uint32_t>(graph.edges.size())};
        if (b == 0 && boundary != Boundary::kCycle)
          graph.edges.push_back({source, WorkBlockId{count - 1}, FlowEdgeKind::kException, 0});
        if (b + 1 < count || boundary == Boundary::kCycle)
          graph.edges.push_back({source, WorkBlockId{(b + 1) % count}, FlowEdgeKind::kFallthrough, 1});
        if (b + 1 == count && boundary == Boundary::kThrowEntry)
          graph.edges.push_back({source, WorkBlockId{1}, FlowEdgeKind::kException, 0});
        graph.blocks[b] = {OpId{b}, 1, first, static_cast<std::uint8_t>(graph.edges.size() - first.value)};
        graph.ops[b].block = source;
        graph.phases[b].phase = ExceptionPhase::kBefore;
      }
      if (boundary == Boundary::kCatch) graph.phases[1].phase = ExceptionPhase::kCatch;
      EvaluationPlan plan;
      plan.operations.resize(count);
      if (boundary == Boundary::kCopy || boundary == Boundary::kLaterEmptyCopy) {
        plan.phis.emplace();
        plan.exceptions.emplace();
        plan.phis->bundles.emplace_back().schedule.steps.emplace_back();
        plan.exceptions->placements.push_back(NormalCopies{EdgeId{1}});
        if (boundary == Boundary::kLaterEmptyCopy) {
          plan.phis->bundles.emplace_back();
          plan.exceptions->placements.push_back(NormalCopies{EdgeId{1}});
        }
      }
      PhaseBudget budget({});
      const PhaseCorridors corridors(graph, plan, budget);
      const auto cost = budget.Cost();
      // A corridor without exceptional exits or executable staging needs
      // only its four coordinate fields and the transient edge traversal.
      constexpr auto coordinate_bytes = 4 * sizeof(std::uint32_t);
      constexpr auto traversal_bytes = 3 * sizeof(std::uint8_t);
      PhaseBudget compact({count * (coordinate_bytes + traversal_bytes), cost.work});
      const PhaseCorridors compact_corridors(graph, plan, compact);
      test::Check(compact.ActiveBytes() == count * coordinate_bytes);
      test::Check(compact_corridors.EffectBase(OpId{1}) == corridors.EffectBase(OpId{1}));
      test::Check(cost.bytes - budget.ActiveBytes() == 3 * count);
      const bool joined = boundary == Boundary::kNone || boundary == Boundary::kCopy ||
          boundary == Boundary::kLaterEmptyCopy;
      test::Check(corridors.EffectBase(OpId{0}).has_value() == (boundary != Boundary::kCycle));
      test::Check(corridors.EffectBase(OpId{1}).has_value() == (boundary != Boundary::kCycle));
      if (boundary != Boundary::kCycle)
        test::Check((corridors.EffectBase(OpId{0}) == corridors.EffectBase(OpId{1})) == joined);
      test::Check(corridors.BeforeInSequence(OpId{0}, OpId{1}) == (joined && boundary != Boundary::kCopy));
      PhaseBudget exact({cost.bytes, cost.work});
      (void)PhaseCorridors(graph, plan, exact);
      bool refused = false;
      try {
        PhaseBudget short_budget({cost.bytes - 1, cost.work});
        (void)PhaseCorridors(graph, plan, short_budget);
      } catch (EvaluationError error) { refused = error == EvaluationError::kResourceLimit; }
      test::Check(refused);
    }
}
void BatchDefinitions() {
  RecoveryFlow flow;
  flow.events.resize(5); flow.bindings.resize(2);
  for (auto& binding : flow.bindings) {
    binding.kind = BindingKind::kCompilerTemporary; binding.exposure = FlowBindingExposure::kPrivate;
  }
  for (const auto point : {FlowPoint{0}, FlowPoint{2}})
    for (const auto binding : {SymbolId{0}, SymbolId{1}})
      flow.definitions.push_back({point, binding, FlowDefinitionKind::kAssignment});
  const auto edge = [&](std::uint32_t from, std::uint32_t to, FlowCompletion completion) {
    const auto id = flow.edges.size();
    flow.edges.push_back({FlowPoint{from}, FlowPoint{to}, completion,
        flow.events[to].incoming, flow.events[from].outgoing});
    flow.events[to].incoming = id; flow.events[from].outgoing = id;
  };
  edge(0, 1, FlowCompletion::kNormal); edge(1, 2, FlowCompletion::kNormal);
  edge(2, 3, FlowCompletion::kNormal); edge(1, 4, FlowCompletion::kThrow);
  std::vector<LiveBinding> queries;
  for (const auto point : {FlowPoint{2}, FlowPoint{3}, FlowPoint{4}})
    for (const auto binding : {SymbolId{0}, SymbolId{1}}) queries.push_back({point, binding});
  TreeCheckBudget budget({}); const FlowDefinitionIndex batches(flow, budget);
  const auto live = AnalyzeFlowLiveness(flow, batches, {}, queries);
  test::Check(std::holds_alternative<FlowLiveness>(live));
  const auto built = AnalyzeFlowDefinitions(flow, std::get<FlowLiveness>(live), batches, {}, queries);
  test::Check(std::holds_alternative<FlowDefinitions>(built));
  const auto& facts = std::get<FlowDefinitions>(built).reads;
  test::Check(facts.size() == queries.size());
  for (std::size_t i = 0; i < queries.size(); ++i) {
    // Queries at the committing point still see INCOMING values. Its outgoing
    // normal route sees both new values; the bypassing throw sees both old ones.
    const auto expected = queries[i].binding.value + (queries[i].point == FlowPoint{3} ? 2 : 0);
    test::Check(facts[i] == ReachingDefinition{queries[i].point, FlowDefinitionId{expected}});
  }
  // Two definitions of one binding at the same point have no defined order.
  flow.definitions.push_back(flow.definitions.front());
  bool rejected = false;
  try { const FlowDefinitionIndex duplicate(flow, budget); }
  catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  test::Check(rejected);
}
void InvocationSave() {
  ValueProgram graph;
  const WorkBlockId entry{0}, commit{1}, call{2}, handler{3};
  const OpId update{0}, invoke{1};
  const ValueId parameter{0}, updated{1};
  graph.blocks.resize(4);
  graph.phases.resize(4);
  graph.ops.resize(2);
  graph.phases[entry.value].phase = ExceptionPhase::kBefore;
  graph.phases[entry.value].operation = update;
  graph.phases[commit.value].phase = ExceptionPhase::kCommit;
  graph.phases[commit.value].operation = update;
  graph.phases[call.value].phase = ExceptionPhase::kBefore;
  graph.phases[call.value].operation = invoke;
  graph.phases[handler.value].phase = ExceptionPhase::kCatch;
  graph.ops[update.value].block = entry;
  graph.ops[update.value].result = updated;
  graph.ops[invoke.value].block = call;
  graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  graph.values.push_back({OpResult{update, commit}, ValueKinds::Language(), {}});
  graph.edges = {{entry, commit, FlowEdgeKind::kFallthrough, 0}, {commit, call, FlowEdgeKind::kFallthrough, 0},
                 {entry, handler, FlowEdgeKind::kException, 0}, {call, handler, FlowEdgeKind::kException, 0}};
  graph.exceptional_exits = {{update, {}, LanguageEffect::kNone, {}}, {invoke, {}, LanguageEffect::kNone, {}}};
  EvaluationPlan plan;
  plan.phis.emplace(); plan.exceptions.emplace();
  plan.exceptions->slots.resize(1);
  for (const auto [operation, input, edge] : {std::tuple{update, parameter, EdgeId{2}},
                                              std::tuple{invoke, updated, EdgeId{3}}}) {
    const auto first = static_cast<std::uint32_t>(plan.phis->copies.size());
    plan.phis->bundles.push_back({edge, first, 1, {}, {}});
    plan.phis->copies.push_back({parameter, input});
    plan.phis->projection.push_back(PhiCopyUse::kRetained);
    plan.exceptions->staging.push_back(CatchSlotId{0});
    plan.exceptions->placements.push_back(ThrowCopies{edge, operation, handler});
  }
  TreeCheckBudget budget({});
  const auto stages = BuildExceptionResultStages(graph, plan, entry, budget);
  const auto index = IndexExceptionResultStages(graph, plan, entry, stages, budget);
  test::Check(stages.slots[0] == ExceptionResultStageStatus::kProven && index.writes.size() == 2);
  test::Check(index.invocation.count == 1 && !index.writes[index.invocation.first].producer);
  test::Check(index.copies[0] == ExceptionResultWriteId{index.invocation.first});
  test::Check(index.writes[index.copies[1]->value].producer == update);
  // The original first block can be revisited. No new invocation save runs
  // on that backedge, so this demand for the original parameter is stale.
  graph.edges.push_back({call, entry, FlowEdgeKind::kTaken, 0});
  const auto stale = BuildExceptionResultStages(graph, plan, entry, budget);
  test::Check(stale.slots[0] == ExceptionResultStageStatus::kUnproven && stale.writes.empty());
  bool rejected = false;
  try { VerifyExceptionResultStages(graph, plan, entry, stages, budget); }
  catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  test::Check(rejected);
}
}  // namespace
int main() {
  IteratorResultStageBoundary();
  CorridorLinks();
  BatchDefinitions();
  InvocationSave();
  for (bool reverse : {false, true}) for (bool competing : {false, true}) {
    StageWork previous{};
    for (const std::uint32_t count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = ResultStages(count, reverse, competing);
      std::cout << "stages " << count << " reverse " << reverse << " competing " << competing << " work " << work.build << "\n";
      if (count >= 400) test::Check(work.build < previous.build * 3 && work.index < previous.index * 3 &&
          work.emit < previous.emit * 3 && work.prefix < previous.prefix * 3);
      previous = work;
    }
  }
  for (bool reverse : {false, true}) for (auto repeat : {Repeat::kReinitialize, Repeat::kStale})
    for (auto count : {1U, 201U}) (void)ResultStages(count, reverse, false, repeat);
}
