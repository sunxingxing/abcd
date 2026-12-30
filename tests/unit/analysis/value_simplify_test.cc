// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/value_simplify.h"
#include "../../../src/analysis/value_edits.h"
#include "../../../src/analysis/copy_observations.h"
#include "../../../src/analysis/value_columns.h"
#include "../../../src/analysis/method_analysis_context.h"
#include "../../../src/analysis/value_rewrite.h"
#include "../../../src/analysis/value_phi_literals.h"

#include <array>
#include <cstdlib>
#include <limits>
#include <thread>

namespace {
using namespace abcd::analysis;
void Check(bool condition) {
  if (!condition) std::abort();
}

void AppendUse(ValueProgram& graph, OpId owner, ValueId operand, OperandRole role) {
  const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
  auto& value = graph.values[operand.value];
  graph.uses.push_back({owner, role, ReadPurpose::kOperand, operand, {}, {},
                        {}, value.first_use});
  if (value.first_use) graph.uses[value.first_use->value].previous = id;
  value.first_use = id;
}

ValueProgram CopyChain(std::uint32_t length) {
  ValueProgram graph;
  graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  for (std::uint32_t i = 0; i < length; ++i) {
    graph.origins.push_back({{i}, {i}, {}});
    graph.values.push_back({OpResult{OpId{i}}, ValueKinds::Language(), {}});
    graph.ops.push_back({ValueCopy{}, {0}, i, {i}, 1, ValueId{i + 1},
        LanguageEffect::kNone, LanguageEffect::kNone,
        ExceptionalCompletion::kImpossible, {i}});
    AppendUse(graph, OpId{i}, ValueId{i}, OperandRole::kInput);
  }
  graph.origins.push_back({{length}, {length}, {}});
  graph.ops.push_back({ValueReturn{}, {0}, length, {length}, 1, {},
      LanguageEffect::kNone, LanguageEffect::kNone,
      ExceptionalCompletion::kImpossible, {length}});
  AppendUse(graph, OpId{length}, ValueId{length}, OperandRole::kReturnValue);
  graph.blocks.push_back({{0}, length + 1, {0}, 0});
  return graph;
}

void CopyObservationOrder() {
  auto observe = [](const ValueProgram& graph) {
    std::vector<std::uint32_t> seen;
    const auto result = VisitCopyObservations(graph, ValueId{0},
        [&](UseId use, const OperandUse&) { seen.push_back(use.value); });
    Check(std::holds_alternative<std::monostate>(result));
    return seen;
  };
  Check(observe(CopyChain(4096)) == std::vector<std::uint32_t>{4096});
  auto graph = CopyChain(2);
  // A newer sibling is traversed first. Its child must wait for the
  // older sibling's direct observation, even after draining the queue.
  auto append = [&](ValueId input, bool copy) {
    const auto id = static_cast<std::uint32_t>(graph.ops.size());
    auto op = graph.ops[copy ? 0 : 2];
    op.first_use = UseId{id};
    if (copy) {
      op.result = ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{OpId{id}}, ValueKinds::Language(), {}});
    }
    graph.ops.push_back(op);
    AppendUse(graph, OpId{id}, input, copy ? OperandRole::kInput : OperandRole::kReturnValue);
  };
  append({0}, true);
  append({3}, true);
  append({4}, false);
  append({1}, false);
  append({0}, false);
  Check(observe(graph) == std::vector<std::uint32_t>{7, 6, 5, 2});
}

void ExclusiveColumns() {
  auto& rows = abcd::WorkerContext::Current().ValueRows();
  // A cold, large allocation sharing a size-class slot must survive a
  // tiny request without attaching its capacity to the tiny graph.
  detail::ValueColumns::Spare<ValueId> pool;
  std::vector<ValueId> large(256), tiny, reuse;
  const auto capacity = large.capacity();
  const auto* storage = large.data();
  pool.Retire(large);
  pool.Reserve(tiny, 1);
  tiny.resize(1);
  Check(tiny.data() != storage);
  pool.Reserve(reuse, capacity);
  reuse.resize(capacity);
  Check(reuse.data() == storage);
  auto small = CopyChain(3);
  auto big = CopyChain(200);
  const auto* first = small.ops.data();
  const auto* second = big.ops.data();
  rows.RetireEdits(small);
  rows.RetireEdits(big);
  Check(small.ops.empty() && big.ops.empty());
  std::vector<ValueOp> a, b, c;
  rows.ops.Reserve(a, 3);
  rows.ops.Reserve(b, 200);
  rows.ops.Reserve(c, 1);
  a.resize(3);
  b.resize(200);
  c.resize(1);
  Check(a.data() == first && b.data() == second);
  Check(c.data() != first && c.data() != second);
  rows.ops.Retire(a);
  std::thread worker([&] {
    auto& local = abcd::WorkerContext::Current().ValueRows();
    Check(&local != &rows);
    std::vector<ValueOp> other;
    local.ops.Reserve(other, 3);
    other.resize(3);
    Check(other.data() != first && other.data() != b.data());
    local.ops.Retire(other);
  });
  worker.join();
  rows.ops.Reserve(a, 3);
  a.resize(3);
  Check(a.data() == first);
}

void IdentityStillChecksOrigins() {
  auto graph = CopyChain(0);
  const auto result = SimplifyValues(graph, graph.revision);
  Check(std::get<ValueSimplifyStats>(result).revision == graph.revision);
  Check(graph.revision.value == 0 && graph.uses.size() == 1);
  graph.ops[0].origin.value = 1;
  Check(std::get<ValueSimplifyError>(SimplifyValues(graph, graph.revision)) ==
        ValueSimplifyError::kInvalidGraph);
  Check(graph.revision.value == 0 && graph.ops[0].origin.value == 1);
}

void ChainsAndRevision() {
  constexpr std::array<std::uint32_t, 4> kChainLengths{1, 200, 201, 4096};
  for (const auto length : kChainLengths) {
    auto graph = CopyChain(length);
    Check(!VerifyValueUses(graph));
    auto result = SimplifyValues(graph, IrRevision{0});
    const auto* stats = std::get_if<ValueSimplifyStats>(&result);
    Check(stats && stats->removed_ops == length && stats->replaced_uses == length);
    Check(graph.revision == IrRevision{1} && graph.cfg_revision == CfgRevision{0});
    Check(std::get<ValueId>(graph.uses[length].operand) == ValueId{0});
    Check(!VerifyValueUses(graph));
    result = SimplifyValues(graph, IrRevision{0});
    Check(std::get<ValueSimplifyError>(result) == ValueSimplifyError::kStaleRevision);
    result = SimplifyValues(graph, IrRevision{1});
    stats = std::get_if<ValueSimplifyStats>(&result);
    Check(stats && stats->removed_ops == 0 && stats->replaced_uses == 0);
    Check(graph.revision == IrRevision{1});
  }
}

// Two original incoming edges share each literal; a third incoming value
// prevents phi identity collapse. All phis remain live through a pure chain.
ValueProgram SharedPhiLiterals(std::uint32_t count, ValueOperand literal) {
  ValueProgram graph;
  graph.blocks = {{{0}, count + 1, {0}, 2},
                  {{count + 1}, 1, {2}, 2},
                  {{count + 2}, 1, {4}, 1},
                  {{count + 3}, count + 1, {5}, 0}};
  graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0},
                 {{0}, {3}, FlowEdgeKind::kFallthrough, 1},
                 {{1}, {2}, FlowEdgeKind::kTaken, 0},
                 {{1}, {3}, FlowEdgeKind::kFallthrough, 1},
                 {{2}, {3}, FlowEdgeKind::kTaken, 0}};
  graph.values.push_back(
      {EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  for (std::uint32_t i = 0; i < count; ++i)
    graph.values.push_back({OpResult{OpId{i}, {}}, ValueKinds::Language(), {}});
  for (std::uint32_t i = 0; i < count; ++i)
    graph.values.push_back({PhiDefinition{{3}}, ValueKinds::Language(), {}});
  for (std::uint32_t i = 0; i < count; ++i)
    graph.values.push_back(
        {OpResult{OpId{count + 3 + i}, {}}, ValueKinds::Language(), {}});
  const auto add_use = [&](OperandUse use) {
    const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
    if (const auto* value = std::get_if<ValueId>(&use.operand)) {
      auto& def = graph.values[value->value];
      use.next = def.first_use;
      if (use.next) graph.uses[use.next->value].previous = id;
      def.first_use = id;
    }
    graph.uses.push_back(use);
  };
  const auto add_op = [&](ValueOperation operation, WorkBlockId block,
                          std::uint32_t order, std::optional<ValueId> result,
                          std::initializer_list<ValueOperand> inputs,
                          OperandRole role) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    graph.ops.push_back({operation, block, order,
                         UseId{static_cast<std::uint32_t>(graph.uses.size())},
                         static_cast<std::uint32_t>(inputs.size()), result,
                         LanguageEffect::kNone, LanguageEffect::kNone,
                         ExceptionalCompletion::kImpossible,
                         OriginId{id.value}});
    graph.origins.push_back({InputSiteId{id.value}, {id.value}, {}});
    for (const auto& input : inputs)
      add_use({id, role, ReadPurpose::kOperand, input, {}, {}, {}, {}});
  };
  for (std::uint32_t i = 0; i < count; ++i)
    add_op(ValueCopy{}, {0}, i, ValueId{i + 1}, {literal}, OperandRole::kInput);
  add_op(ValueBranch{UnaryOperator::kToBoolean}, {0}, count, {}, {ValueId{0}},
         OperandRole::kCondition);
  add_op(ValueBranch{UnaryOperator::kToBoolean}, {1}, 0, {}, {ValueId{0}},
         OperandRole::kCondition);
  add_op(ValueJump{}, {2}, 0, {}, {}, OperandRole::kInput);
  for (std::uint32_t i = 0; i < count; ++i) {
    add_op(ValueBinary{BinaryOperator::kStrictEqual}, {3}, i,
           ValueId{2 * count + 1 + i},
           {ValueId{count + 1 + i}, i ? ValueOperand{ValueId{2 * count + i}}
                                      : ValueOperand{ValueId{0}}},
           OperandRole::kLeft);
    graph.uses.back().role = OperandRole::kRight;
  }
  add_op(ValueReturn{}, {3}, count, {}, {ValueId{3 * count}},
         OperandRole::kReturnValue);
  for (std::uint32_t i = 0; i < count; ++i)
    for (const auto edge : {1U, 3U, 4U})
      add_use({ValueId{count + 1 + i},
               OperandRole::kPhiInput,
               ReadPurpose::kOperand,
               ValueId{edge == 4 ? 0 : i + 1},
               EdgeId{edge},
               {},
               {},
               {}});
  return graph;
}
void NormalAvailabilityOwnership() {
  auto graph = SharedPhiLiterals(1, IntegerLiteral{7});
  std::shared_ptr<const DominatorTree> retained;
  {
    const MethodAnalysisContext scope(graph);
    Check(!VerifyValueUses(graph));
    Check(!MethodAnalysisContext::ShareNormalDominators(graph));
    Check(!CheckNormalValueFlow(graph));
    retained = MethodAnalysisContext::ShareNormalDominators(graph);
    Check(retained && retained->nodes.size() == graph.blocks.size());
    const auto order = std::get<MethodOrder>(VerifyMethodOrder(graph));
    Check(order.Matches(graph) && order.shared == retained);
    {
      const EnsureMethodAnalysis nested(graph);
      Check(MethodAnalysisContext::ShareNormalDominators(graph) == retained);
    }
    Check(!CheckNormalValueFlow(graph));
    Check(MethodAnalysisContext::ShareNormalDominators(graph) == retained);
    auto candidate = graph;
    Check(!MethodAnalysisContext::ShareNormalDominators(candidate));
    Check(!CheckValueOnlyRewrite(graph, candidate));
    // Equal cardinalities and revisions do not prove control identity.
    candidate.edges[0].target = WorkBlockId{2};
    Check(CheckValueOnlyRewrite(graph, candidate) == ValueAvailabilityError::kInvalidGraph);
    candidate = graph;
    // Even with identical edges, a repeated incoming Phi occurrence fails.
    candidate.uses.back().incoming = EdgeId{3};
    Check(CheckValueOnlyRewrite(graph, candidate) == ValueAvailabilityError::kInvalidPhi);
    {
      const MethodAnalysisContext nested(candidate);
      Check(CheckNormalValueFlow(candidate) == ValueAvailabilityError::kInvalidPhi);
      Check(!MethodAnalysisContext::ShareNormalDominators(candidate));
    }
    Check(MethodAnalysisContext::ShareNormalDominators(graph) == retained);
    ++graph.cfg_revision.value;
    Check(!order.Matches(graph));
    graph.blocks[0].first_edge.value = 1;
    Check(!MethodAnalysisContext::ShareNormalDominators(graph));
    Check(CheckNormalValueFlow(graph) == ValueAvailabilityError::kInvalidGraph);
  }
  Check(retained->Dominates({0}, {3}));
  auto linear = CopyChain(2);
  const MethodAnalysisContext scope(linear);
  Check(!CheckNormalValueFlow(linear));
  ++linear.revision.value;
  linear.ops.front().order = 1;
  Check(!MethodAnalysisContext::ShareNormalDominators(linear));
  Check(CheckNormalValueFlow(linear) == ValueAvailabilityError::kInvalidGraph);
}

void PhiLiteralOccurrences() {
  {
    auto graph = SharedPhiLiterals(1, IntegerLiteral{7});
    // Import keeps an unreachable instruction after the live branch in
    // the same block. Splitting its outgoing edge must use the branch PC.
    auto dead = graph.ops[1];
    dead.operation = ValueNop{};
    dead.life = ValueLife::kRemoved;
    dead.order = 2;
    dead.use_count = 0;
    dead.origin = OriginId{static_cast<std::uint32_t>(graph.origins.size())};
    graph.origins.push_back({InputSiteId{99}, {99}, {}});
    graph.ops.insert(graph.ops.begin() + 2, dead);
    ++graph.blocks[0].op_count;
    for (auto& block : graph.blocks)
      if (block.first_op.value >= 2) ++block.first_op.value;
    for (auto& use : graph.uses)
      if (auto* op = std::get_if<OpId>(&use.owner); op && op->value >= 2) ++op->value;
    for (auto& value : graph.values)
      if (auto* op = std::get_if<OpResult>(&value.origin); op && op->op.value >= 2) ++op->op.value;
    const auto result = MaterializePhiLiterals(graph, graph.revision);
    const auto* stats = std::get_if<ValueSimplifyStats>(&result);
    Check(stats && stats->specialized_edges == 2);
    const auto& split = graph.blocks[graph.edges[1].target.value];
    const auto& jump = graph.ops[split.first_op.value + split.op_count - 1];
    Check(std::holds_alternative<ValueJump>(jump.operation));
    Check(graph.origins[jump.origin.value].site == InputSiteId{1});
  }
  const std::array<ValueOperand, 3> literals{
      IntegerLiteral{7}, Float64Bits{UINT64_C(0x8000000000000000)},
      Float64Bits{UINT64_C(0x7ff8000000000042)}};
  for (const auto count : {1U, 200U, 201U, 400U, 800U})
    for (const auto& literal : literals) {
      auto graph = SharedPhiLiterals(count, literal);
      Check(!VerifyValueUses(graph));
      const auto result = MaterializePhiLiterals(graph, graph.revision);
      const auto* stats = std::get_if<ValueSimplifyStats>(&result);
      Check(stats && stats->specialized_edges == 2 && graph.blocks.size() == 6);
      Check(graph.cfg_revision == CfgRevision{1});
      for (std::size_t i = graph.ops.size() - 2 * count - 2;
           i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i];
        if (!std::holds_alternative<ValueCopy>(op.operation)) continue;
        const auto& actual = graph.uses[op.first_use.value].operand;
        std::visit(
            [&](const auto& expected) {
              using T = std::decay_t<decltype(expected)>;
              const auto* got = std::get_if<T>(&actual);
              Check(got);
              if constexpr (std::is_same_v<T, SpecialValue>)
                Check(*got == expected);
              else
                Check(got->value == expected.value);
            },
            literal);
      }
      const auto second = MaterializePhiLiterals(graph, graph.revision);
      const auto* again = std::get_if<ValueSimplifyStats>(&second);
      Check(again && !again->specialized_edges && !again->replaced_uses &&
            !again->removed_ops);
    }
  for (const auto effect :
       {LanguageEffect::kHeapRead, LanguageEffect::kHeapWrite}) {
    auto graph = SharedPhiLiterals(1, IntegerLiteral{7});
    graph.ops[0].normal = effect;
    const auto result = MaterializePhiLiterals(graph, graph.revision);
    const auto* stats = std::get_if<ValueSimplifyStats>(&result);
    Check(stats && !stats->specialized_edges &&
          graph.ops[0].life == ValueLife::kLive);
  }
  auto before = SharedPhiLiterals(201, IntegerLiteral{7});
  auto limited = before;
  Check(limited.blocks.size() == before.blocks.size() &&
        limited.revision == before.revision);
}

void EquivalentPhiEquations() {
  for (const auto count : {3U, 200U, 201U, 400U, 800U}) {
    auto graph = SharedPhiLiterals(count, IntegerLiteral{7});
    const ValueId first{count + 1}, last{2 * count};
    for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
      const auto& use = graph.uses[i];
      const auto* phi = std::get_if<ValueId>(&use.owner);
      if (!phi) continue;
      const auto edge = std::get<EdgeId>(*use.incoming);
      // The final phi retains the same multiset of inputs in different
      // arrival slots. Only the other equations are equivalent.
      const auto parameter_edge = *phi == last ? EdgeId{1} : EdgeId{4};
      Check(!ReplaceUse(graph, UseId{i}, ValueId{edge == parameter_edge ? 0U : 1U}));
    }
    const auto result = SimplifyValues(graph, graph.revision);
    const auto* stats = std::get_if<ValueSimplifyStats>(&result);
    Check(stats && stats->removed_phis == count - 2);
    Check(graph.values[first.value].life == ValueLife::kLive);
    Check(graph.values[last.value].life == ValueLife::kLive);
    Check(!VerifyValueUses(graph));
  }
}

void PhiLiteralScaling() {
  for (const auto count : {200U, 201U, 400U, 800U}) {
    const auto before = SharedPhiLiterals(count, IntegerLiteral{7});
    auto graph = before;
    Check(std::holds_alternative<ValueSimplifyStats>(MaterializePhiLiterals(graph, graph.revision)));
  }
}

void JumpCycles() {
  for (const std::uint32_t length : {1U, 2U, 16U, 200U, 201U}) {
    ValueProgram graph;
    for (std::uint32_t i = 0; i <= length; ++i) {
      graph.blocks.push_back({{i}, 1, {i}, 1});
      graph.ops.push_back({ValueJump{}, {i}, 0, {0}, 0, {}, LanguageEffect::kNone,
          LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {i}});
      graph.origins.push_back({{i}, {i}, {}});
      graph.edges.push_back({{i}, {i == length ? 1U : i + 1}, FlowEdgeKind::kTaken, 0});
    }
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
      const auto result = SimplifyValues(graph, graph.revision);
      const auto* stats = std::get_if<ValueSimplifyStats>(&result);
      Check(stats && stats->specialized_edges == 0 && graph.blocks.size() == length + 1);
    }
  }
}

void LiteralRoots() {
  const std::array<ValueOperand, 5> literals{IntegerLiteral{-7}, SpecialValue::kNull,
      SpecialValue::kUndefined, Float64Bits{UINT64_C(0x8000000000000000)},
      Float64Bits{UINT64_C(0x7ff8000000000042)}};
  for (const auto length : {1U, 200U, 201U, 4096U}) for (const auto& literal : literals) {
    auto before = CopyChain(length);
    Check(!ReplaceLiteralUse(before, UseId{0}, literal));
    auto after = before;
    const auto simplified = SimplifyValues(after, after.revision);
    const auto* stats = std::get_if<ValueSimplifyStats>(&simplified);
    Check(stats && stats->removed_ops == length);
    Check(after.uses[length].operand.index() == literal.index());
    std::visit([&](const auto& expected) {
      using T = std::decay_t<decltype(expected)>;
      const auto& actual = std::get<T>(after.uses[length].operand);
      if constexpr (std::is_same_v<T, SpecialValue>) Check(actual == expected);
      else Check(actual.value == expected.value);
    }, literal);
    Check(!VerifyValueUses(after));
    after.revision = before.revision;
    std::vector<ValueId> roots(length + 1, ValueId{1}); roots[0] = {0};
    Check(std::holds_alternative<ValueRewriteProof>(VerifyValueRewrite(before, after, roots)));
    after.uses[length].operand = IntegerLiteral{99};
    Check(std::holds_alternative<ValueRewriteError>(VerifyValueRewrite(before, after, roots)));
  }
  auto effectful = CopyChain(2);
  Check(!ReplaceLiteralUse(effectful, UseId{0}, IntegerLiteral{7}));
  effectful.ops[0].normal = LanguageEffect::kHeapWrite;
  const auto result = SimplifyValues(effectful, effectful.revision);
  Check(std::holds_alternative<ValueSimplifyStats>(result));
  Check(effectful.ops[0].life == ValueLife::kLive &&
      std::holds_alternative<ValueId>(effectful.uses.back().operand));
}

void FailureRollback() {
  constexpr std::uint32_t kLength = 201;
  auto graph = CopyChain(kLength);
  graph.input.sites = {OpId{0}, {}, OpId{kLength}};
  graph.input.values = {ValueId{1}, ValueId{0}};
  const auto* sites = graph.input.sites.data();
  const auto* inputs = graph.input.values.data();
  const auto* ops = graph.ops.data();
  const auto original = std::get<ValueId>(graph.uses[kLength].operand);
  const auto check_original = [&] {
    Check(graph.revision == IrRevision{0});
    Check(std::get<ValueId>(graph.uses[kLength].operand) == original);
    for (const auto& op : graph.ops) Check(op.life == ValueLife::kLive);
    Check(!VerifyValueUses(graph));
  };
  graph.revision.value = std::numeric_limits<std::uint64_t>::max();
  auto result = SimplifyValues(graph, graph.revision);
  Check(std::get<ValueSimplifyError>(result) == ValueSimplifyError::kRevisionLimit);
  graph.revision.value = 0;
  check_original();
  Check(graph.input.sites.data() == sites && graph.input.values.data() == inputs && graph.ops.data() == ops);
  // A rejected draft may donate capacity, never the rewritten contents.
  auto retry = CopyChain(kLength);
  Check(std::get<ValueSimplifyStats>(SimplifyValues(retry, {})).removed_ops == kLength);
  Check(retry.ops.data() != ops && retry.input.sites.empty() && retry.input.values.empty());
  check_original();
  Check(!ReplaceUse(graph, UseId{0}, ValueId{kLength}));
  result = SimplifyValues(graph, graph.revision);
  // A copy-only cycle violates ordinary SSA availability before aliasing starts.
  Check(std::get<ValueSimplifyError>(result) == ValueSimplifyError::kInvalidGraph);
  Check(graph.revision == IrRevision{0});
}

void KeepObservable() {
  auto graph = CopyChain(1);
  // A getter with an unused result still executes. Its copy input is replaced,
  // but the operation, exception edge and original PC are never elided.
  graph.values.push_back({OpResult{OpId{1}}, ValueKinds::Language(), {}});
  graph.ops[1] = {ValueNamedRead{{0}}, {0}, 1, {1}, 1, ValueId{2},
      LanguageEffect::kHeapRead | LanguageEffect::kUserCode,
      LanguageEffect::kHeapRead, ExceptionalCompletion::kMayThrow, {1}};
  graph.uses[1].role = OperandRole::kBase;
  graph.origins.push_back({{2}, {2}, {}});
  graph.ops.push_back({ValueReturn{}, {0}, 2, {2}, 1, {},
      LanguageEffect::kNone, LanguageEffect::kNone,
      ExceptionalCompletion::kImpossible, {2}});
  AppendUse(graph, OpId{2}, ValueId{1}, OperandRole::kReturnValue);
  graph.blocks[0].op_count = 3;
  graph.exceptional_exits.push_back({{1}, {1}, LanguageEffect::kHeapRead});
  graph.input.sites = {OpId{0}, OpId{1}, OpId{2}};
  graph.input.values = {ValueId{0}, ValueId{1}, ValueId{2}};
  const auto* sites = graph.input.sites.data();
  const auto* inputs = graph.input.values.data();
  const auto* exits = graph.exceptional_exits.data();
  auto changed = graph;
  changed.exceptional_exits.front().handler = ValueHandler{{{0}, {0}, {0}}, {0}};
  const std::array<ValueId, 3> identities{ValueId{0}, ValueId{1}, ValueId{2}};
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(graph, changed, identities)) ==
      ValueRewriteError::kEffect);
  const auto result = SimplifyValues(graph, IrRevision{0});
  const auto* stats = std::get_if<ValueSimplifyStats>(&result);
  Check(stats && stats->removed_ops == 1 && stats->replaced_uses == 2);
  Check(graph.ops[1].life == ValueLife::kLive);
  Check(graph.origins[1].disposition == OriginDisposition::kRetained);
  Check(graph.exceptional_exits.size() == 1 && graph.exceptional_exits.data() == exits);
  Check(graph.input.sites.data() == sites && graph.input.values.data() == inputs);
  Check(graph.input.sites == changed.input.sites && graph.input.values == changed.input.values);
  changed = graph;
  changed.ops[1].operand_provenance = OperandProvenance::kImported;
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(graph, changed, identities)) == ValueRewriteError::kOrigin);
  changed = graph;
  changed.input.sites[1].reset();
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(graph, changed, identities)) == ValueRewriteError::kOrigin);
  changed = graph;
  changed.input.values[0] = ValueId{2};
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(graph, changed, identities)) == ValueRewriteError::kOrigin);
  Check(!VerifyValueUses(graph));
}

void DeadPhiCycle() {
  ValueProgram graph;
  graph.blocks.push_back({{0}, 1, {0}, 1});
  graph.edges.push_back({{0}, {0}, FlowEdgeKind::kTaken, 0});
  graph.origins.push_back({{0}, {0}, {}});
  graph.ops.push_back({ValueJump{}, {0}, 0, {0}, 0, {},
      LanguageEffect::kNone, LanguageEffect::kNone,
      ExceptionalCompletion::kImpossible, {0}});
  graph.values.push_back({PhiDefinition{{0}}, ValueKinds::Language(), UseId{1}});
  graph.values.push_back({EntryDefinition{ParameterEntry{0}},
                         ValueKinds::Language(), UseId{0}});
  graph.uses.push_back({ValueId{0}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{1}, MethodEntryKey{}, {}, {}, {}});
  graph.uses.push_back({ValueId{0}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{0}, EdgeId{0}, {}, {}, {}});
  Check(!VerifyValueUses(graph));
  {
    // The entry reaches the phi before the second input is checked.
    // That earlier reach must not exempt the backedge from agreement.
    auto mismatch = graph;
    mismatch.values.push_back({EntryDefinition{ParameterEntry{1}}, ValueKinds::Language(), {}});
    Check(!ReplaceUse(mismatch, UseId{1}, ValueId{2}));
    const std::array roots{ValueId{1}, ValueId{1}, ValueId{2}};
    Check(std::get<ValueRewriteError>(VerifyValueRewrite(mismatch, mismatch, roots)) ==
          ValueRewriteError::kAlias);
  }
  const auto result = SimplifyValues(graph, IrRevision{0});
  const auto* stats = std::get_if<ValueSimplifyStats>(&result);
  Check(stats && stats->removed_phis == 1 && stats->removed_ops == 0);
  Check(graph.values[0].life == ValueLife::kRemoved);
  Check(graph.values[1].life == ValueLife::kLive);
  Check(graph.ops[0].life == ValueLife::kLive);
  Check(!VerifyValueUses(graph));
}

void GroundingFrontier() {
  for (const unsigned count : {1U, 200U, 201U, 4096U}) {
    auto original = CopyChain(count);
    auto after = original;
    std::vector<ValueId> roots(count + 1, ValueId{0});
    for (unsigned i = 1; i <= count; ++i) Check(!ReplaceUse(after, UseId{i}, ValueId{0}));
    const auto verify = [&] { return VerifyValueRewrite(original, after, roots); };
    Check(std::holds_alternative<ValueRewriteProof>(verify()));
    // An anchored prefix cannot justify a detached cycle, even though
    // every local copy equation has the same proposed representative.
    Check(!ReplaceUse(original, UseId{count / 2}, ValueId{count}));
    Check(std::get<ValueRewriteError>(verify()) == ValueRewriteError::kUnanchored);
    Check(!ReplaceUse(original, UseId{count / 2}, ValueId{count / 2}));
    Check(std::holds_alternative<ValueRewriteProof>(verify()));
    // A standalone edited graph needs its own link check, even if both
    // graphs carry the same revisions and all operand values look valid.
    after.values.front().first_use.reset();
    Check(std::get<ValueRewriteError>(verify()) == ValueRewriteError::kShape);
  }
}

void RewriteCertificate() {
  const auto before = CopyChain(2);
  auto after = before;
  Check(std::holds_alternative<ValueSimplifyStats>(SimplifyValues(after, {})));
  // The checker consumes an uncommitted candidate; publication increments the
  // revision only after checking. A stale committed revision must be rejected.
  const std::array<ValueId, 3> roots{ValueId{0}, ValueId{0}, ValueId{0}};
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(before, after, roots)) ==
        ValueRewriteError::kRevision);
  after.revision = before.revision;
  Check(std::holds_alternative<ValueRewriteProof>(VerifyValueRewrite(before, after, roots)));
  after.origins[0].pc.value += 1;
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(before, after, roots)) ==
        ValueRewriteError::kOrigin);
  after.origins[0].pc = before.origins[0].pc;
  after.ops[2].normal = LanguageEffect::kHeapRead;
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(before, after, roots)) ==
        ValueRewriteError::kEffect);
  after.ops[2].normal = LanguageEffect::kNone;
  auto invented = roots;
  invented[0] = ValueId{1};
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(before, after, invented)) ==
        ValueRewriteError::kAlias);
  after.uses[2].role = OperandRole::kCondition;
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(before, after, roots)) ==
        ValueRewriteError::kOperand);
}
}  // namespace

int main() {
  CopyObservationOrder();
  ExclusiveColumns();
  NormalAvailabilityOwnership();
  EquivalentPhiEquations();
  PhiLiteralOccurrences();
  PhiLiteralScaling();
  JumpCycles();
  LiteralRoots();
  IdentityStillChecksOrigins();
  ChainsAndRevision();
  FailureRollback();
  KeepObservable();
  DeadPhiCycle();
  GroundingFrontier();
  RewriteCertificate();
}
