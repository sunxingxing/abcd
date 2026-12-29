// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/normal_plan_checks.h"
#include "../../../src/source/evaluation_flow.h"
#include "../../../src/source/exception_copy_emission.h"
#include "../../../src/source/evaluation_aliases.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"

#include <cstdlib>
#include <cstdio>
#include <source_location>
#include <utility>

namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool condition, std::source_location at = std::source_location::current()) {
  if (!condition) { std::fprintf(stderr, "%s:%u: check failed\n", at.file_name(), at.line()); std::abort(); }
}
class Fixture {
 public:
  Fixture() {
    graph.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},
                             analysis::ValueKinds::Language(), {}});
  }
  analysis::OpId Add(analysis::ValueOperation operation, bool result,
      std::initializer_list<std::pair<analysis::OperandRole, analysis::ValueOperand>> operands,
      analysis::LanguageEffect effects = analysis::LanguageEffect::kNone) {
    return Add(operation, result, std::span(operands.begin(), operands.size()), effects);
  }
  analysis::OpId Add(analysis::ValueOperation operation, bool result,
      std::span<const std::pair<analysis::OperandRole, analysis::ValueOperand>> operands,
      analysis::LanguageEffect effects = analysis::LanguageEffect::kNone) {
    const analysis::OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    std::optional<analysis::ValueId> value;
    if (result) {
      value = analysis::ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({analysis::OpResult{id}, analysis::ValueKinds::Language(), {}});
    }
    graph.ops.push_back({operation, {0}, id.value,
        {static_cast<std::uint32_t>(graph.uses.size())}, static_cast<std::uint32_t>(operands.size()),
        value, effects, effects, effects == analysis::LanguageEffect::kNone
            ? analysis::ExceptionalCompletion::kImpossible : analysis::ExceptionalCompletion::kMayThrow,
        {id.value}});
    for (const auto& [role, operand] : operands) {
      const analysis::UseId use{static_cast<std::uint32_t>(graph.uses.size())};
      analysis::OperandUse occurrence{id, role, analysis::ReadPurpose::kOperand, operand, {}, {}, {}, {}};
      if (const auto* input = std::get_if<analysis::ValueId>(&operand)) {
        auto& definition = graph.values[input->value];
        occurrence.next = definition.first_use;
        if (occurrence.next) graph.uses[occurrence.next->value].previous = use;
        definition.first_use = use;
      }
      graph.uses.push_back(occurrence);
    }
    return id;
  }
  void Read() {
    Add(analysis::ValueNamedRead{{0}}, true, {{analysis::OperandRole::kBase, analysis::ValueId{0}}},
        analysis::LanguageEffect::kHeapRead | analysis::LanguageEffect::kUserCode);
  }
  void Write() {
    Add(analysis::ValueNamedWrite{{0}}, false,
        {{analysis::OperandRole::kBase, analysis::ValueId{0}},
         {analysis::OperandRole::kStoredValue, analysis::IntegerLiteral{0}}},
        analysis::LanguageEffect::kHeapWrite | analysis::LanguageEffect::kUserCode);
  }
  void Return(analysis::ValueId value) {
    Add(analysis::ValueReturn{}, false, {{analysis::OperandRole::kReturnValue, value}});
  }
  EvaluationPlan Plan() {
    graph.blocks = {{{0}, static_cast<std::uint32_t>(graph.ops.size()), {0}, 0}};
    auto built = BuildEvaluationPlan(graph);
    Check(std::holds_alternative<EvaluationPlan>(built));
    return std::get<EvaluationPlan>(std::move(built));
  }
  analysis::ValueProgram graph;
};

void CheckedNormalPlan() {
  Fixture fixture;
  fixture.Read();
  fixture.Return({1});
  fixture.graph.blocks = {{{0}, 2, {0}, 0}};
  const auto built = CheckedNormalEvaluation::Build(fixture.graph);
  const auto& checked = std::get<CheckedNormalEvaluation>(built);
  const auto& plan = checked.Plan();
  const auto full_work = std::get<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan));

  auto changed = plan;
  changed.operations.clear();
  const auto other_graph = fixture.graph;
  const auto reject_emission = [&] {
    ExceptionCopyEmission pending;
    pending.entries.push_back(17);
    const auto before = pending;
    const auto result = VerifyEvaluationForFlow(fixture.graph, plan, EvaluationFlow::kNormal,
                                                nullptr, nullptr, &pending);
    Check(std::get<EvaluationFailure>(result) == EvaluationError::kOwnership);
    Check(pending == before);
  };
  reject_emission();
  {
    const ScopedNormalPlans reuse(&checked, nullptr);
    reject_emission();
    Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
    Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, changed)) ==
        EvaluationError::kInvalidGraph);
    Check(std::get<std::uint64_t>(VerifyEvaluationPlan(other_graph, plan)) == full_work);
    ++fixture.graph.cfg_revision.value;
    Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) ==
        EvaluationError::kRevision);
    --fixture.graph.cfg_revision.value;
  }
  Check(std::get<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)) == full_work);
}

void ConstructorProtocol() {
  using namespace analysis;
  for (const auto count : {0U, 1U, 200U, 201U, 402U}) {
    Fixture fixture;
    std::vector<std::pair<OperandRole, ValueOperand>> args;
    for (unsigned i = 0; i < count; ++i) {
      fixture.Read();
      args.emplace_back(OperandRole::kArgument, *fixture.graph.ops.back().result);
    }
    const auto call = fixture.Add(ValueSuperCall{static_cast<std::uint16_t>(count), {}}, true,
        args, LanguageEffect::kUserCode | LanguageEffect::kAllocation);
    const auto result = *fixture.graph.ops[call.value].result;
    const auto guard = fixture.Add(ValueSuperCheck{SuperCheckKind::kRequireInitialized}, false,
        {{OperandRole::kGuardValue, result}}, LanguageEffect::kGuard);
    fixture.graph.uses[fixture.graph.ops[guard.value].first_use.value].purpose = ReadPurpose::kProtocol;
    fixture.Return(result);
    auto plan = fixture.Plan();
    Check(plan.operations[guard.value].kind == EvaluationKind::kRoot);
    Check(plan.operations[call.value].kind == EvaluationKind::kRoot);
    Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
    auto erased = plan; erased.operations[guard.value].kind = EvaluationKind::kElidedPure;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, erased)));
    fixture.graph.uses[fixture.graph.ops[guard.value].first_use.value].purpose = ReadPurpose::kOperand;
    Check(std::holds_alternative<EvaluationFailure>(BuildEvaluationPlan(fixture.graph)));
  }
}

void OrderedOperands(bool reverse) {
  Fixture fixture;
  fixture.Read(); fixture.Read();
  fixture.Add(analysis::ValueBinary{analysis::BinaryOperator::kStrictEqual}, true,
      {{analysis::OperandRole::kLeft, analysis::ValueId{reverse ? 2U : 1U}},
       {analysis::OperandRole::kRight, analysis::ValueId{reverse ? 1U : 2U}}});
  fixture.Return({3});
  auto plan = fixture.Plan();
  Check(plan.operations[1].kind == EvaluationKind::kInline);
  Check(plan.operations[2].kind == EvaluationKind::kInline);
  Check(plan.operations[0].kind == (reverse ? EvaluationKind::kRoot : EvaluationKind::kInline));
  if (reverse) Check(plan.operations[0].temporary == TemporaryReason::kEffectSnapshot);
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  ++plan.revision.value;
  Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) == EvaluationError::kRevision);
}
void Barrier(bool pure_parent) {
  Fixture fixture;
  fixture.Read();
  if (pure_parent) fixture.Add(analysis::ValueUnary{analysis::UnaryOperator::kTypeOf}, true,
      {{analysis::OperandRole::kInput, analysis::ValueId{1}}});
  fixture.Write();
  fixture.Return({pure_parent ? 2U : 1U});
  auto plan = fixture.Plan();
  const auto kept = pure_parent ? 1U : 0U;
  Check(plan.operations[kept].kind == EvaluationKind::kRoot);
  Check(plan.operations[kept].temporary == TemporaryReason::kEffectSnapshot);
  // Forge the very motion the planner refused. The verifier must discover the
  // changed effect sequence independently, including effects in a pure subtree.
  plan.operations[kept] = {EvaluationKind::kInline, fixture.graph.ops.back().first_use, {}};
  Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) == EvaluationError::kOrder);
}
void SharedValue() {
  Fixture fixture;
  fixture.Read();
  fixture.Add(analysis::ValueBinary{analysis::BinaryOperator::kStrictEqual}, true,
      {{analysis::OperandRole::kLeft, analysis::ValueId{1}},
       {analysis::OperandRole::kRight, analysis::ValueId{1}}});
  fixture.Return({2});
  const auto plan = fixture.Plan();
  Check(plan.operations[0].kind == EvaluationKind::kPredicateSnapshot);
  Check(plan.operations[0].temporary == TemporaryReason::kMultipleUses);
  Check(plan.operations[0].consumer == fixture.graph.ops[1].first_use);
  auto late = plan;
  late.operations[0].consumer = analysis::UseId{fixture.graph.ops[1].first_use.value + 1};
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, late)));
  Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(fixture.graph)));
}
// A shared call's argument is initialized inside that call. Moving the call
// into a later RHS must not put the argument's other read before its save.
std::uint64_t NestedSharedValue(std::uint32_t count, bool read_first, bool barrier) {
  using namespace analysis;
  Fixture fixture;
  std::vector<OpId> calls, arguments, properties, barriers;
  for (std::uint32_t i = 0; i < count; ++i) {
    fixture.Read(); const auto property = OpId{static_cast<std::uint32_t>(fixture.graph.ops.size() - 1)};
    const auto callee = *fixture.graph.ops.back().result;
    fixture.Read(); const auto argument = OpId{static_cast<std::uint32_t>(fixture.graph.ops.size() - 1)};
    const auto shared = *fixture.graph.ops.back().result;
    if (barrier) {
      fixture.Write();
      barriers.push_back(OpId{static_cast<std::uint32_t>(fixture.graph.ops.size() - 1)});
    }
    const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 1}, true,
        {{OperandRole::kCallee, callee}, {OperandRole::kReceiver, ValueId{0}},
         {OperandRole::kArgument, shared}}, LanguageEffect::kUserCode);
    const auto result = *fixture.graph.ops.back().result;
    fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, result}},
        LanguageEffect::kHeapRead | LanguageEffect::kUserCode);
    const auto member = *fixture.graph.ops.back().result;
    fixture.Add(ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, read_first ? shared : member},
         {OperandRole::kRight, read_first ? member : shared}});
    const auto comparison = *fixture.graph.ops.back().result;
    fixture.Add(ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, comparison}, {OperandRole::kRight, result}});
    const auto observed = *fixture.graph.ops.back().result;
    fixture.Add(ValueNamedWrite{{0}}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, observed}},
        LanguageEffect::kHeapWrite | LanguageEffect::kUserCode);
    calls.push_back(call); arguments.push_back(argument); properties.push_back(property);
  }
  fixture.Return({0});
  const auto plan = fixture.Plan();
  for (std::size_t i = 0; i < calls.size(); ++i) {
    const auto call = calls[i];
    const UseId argument{fixture.graph.ops[call.value].first_use.value + 2};
    Check(plan.operations[properties[i].value].kind == EvaluationKind::kInline);
    if (barrier) {
      // The member reference still evaluates first. Its argument prefix
      // saves the shared read, then executes the intervening write.
      const auto prefix = plan.argument_prefixes.For(argument);
      Check(prefix.size() == 2 && prefix[0] == arguments[i] && prefix[1] == barriers[i]);
      Check(plan.operations[arguments[i].value].kind == EvaluationKind::kRoot);
      continue;
    }
    Check(plan.operations[arguments[i].value].kind == EvaluationKind::kPredicateSnapshot);
    Check(plan.operations[arguments[i].value].consumer == argument);
    Check(plan.operations[call.value].kind == (read_first ? EvaluationKind::kRoot : EvaluationKind::kPredicateSnapshot));
  }
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  auto late = plan;
  const auto call = calls.front();
  // Forged call motion recreates the original uninitialized nested assignment.
  if (read_first && !barrier) {
    late.operations[call.value] = {EvaluationKind::kPredicateSnapshot,
        fixture.graph.ops[call.value + 1].first_use, TemporaryReason::kMultipleUses};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, late)));
  }
  if (barrier) {
    const auto argument = fixture.graph.ops[call.value].first_use.value + 2;
    const auto first = late.argument_prefixes.operands[argument].first;
    std::swap(late.argument_prefixes.roots[first], late.argument_prefixes.roots[first + 1]);
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, late)));
  }
  Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(fixture.graph)));

  return plan.operations.size();
}
std::uint64_t SharedReadHeap(std::uint32_t count, bool internal) {
  using namespace analysis;
  Fixture fixture;
  fixture.Read(); const auto callee = *fixture.graph.ops.back().result;
  std::vector<ValueId> values;
  std::vector<OpId> definitions;
  using Operand = std::pair<OperandRole, ValueOperand>;
  std::vector<Operand> operands{{OperandRole::kCallee, callee}, {OperandRole::kReceiver, ValueId{0}}};
  for (std::uint32_t i = 0; i < count; ++i) {
    fixture.Read(); values.push_back(*fixture.graph.ops.back().result);
    definitions.push_back(OpId{static_cast<std::uint32_t>(fixture.graph.ops.size() - 1)});
    operands.emplace_back(OperandRole::kArgument, values.back());
  }
  if (internal) for (const auto value : values) operands.emplace_back(OperandRole::kArgument, value);
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, count * (internal ? 2U : 1U)}, true,
      std::span<const Operand>(operands), LanguageEffect::kUserCode);
  const auto result = *fixture.graph.ops.back().result;
  fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, result}},
      LanguageEffect::kHeapRead | LanguageEffect::kUserCode);
  auto combined = *fixture.graph.ops.back().result;
  if (!internal) for (const auto value : values) {
    fixture.Add(ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, value}, {OperandRole::kRight, combined}});
    combined = *fixture.graph.ops.back().result;
  }
  fixture.Add(ValueBinary{BinaryOperator::kStrictEqual}, true,
      {{OperandRole::kLeft, combined}, {OperandRole::kRight, result}});
  fixture.Return(*fixture.graph.ops.back().result);
  const auto plan = fixture.Plan();
  for (const auto id : definitions) Check(plan.operations[id.value].kind == EvaluationKind::kPredicateSnapshot);
  Check(plan.operations[call.value].kind == (internal ? EvaluationKind::kPredicateSnapshot : EvaluationKind::kRoot));
  Check(plan.operations[0].kind == EvaluationKind::kInline);
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  return plan.operations.size();
}
void CrossBlock() {
  Fixture fixture;
  fixture.Read();
  fixture.Add(analysis::ValueJump{}, false, {});
  fixture.Return({1});
  fixture.graph.blocks = {{{0}, 2, {0}, 1}, {{2}, 1, {1}, 0}};
  fixture.graph.edges = {{{0}, {1}, analysis::FlowEdgeKind::kTaken, 0}};
  fixture.graph.ops[2].block = {1}; fixture.graph.ops[2].order = 0;
  const auto built = BuildEvaluationPlan(fixture.graph);
  const auto* plan = std::get_if<EvaluationPlan>(&built);
  // The normal execution corridor owns this exact original use across the jump.
  Check(plan && plan->operations[0].kind == EvaluationKind::kInline);
  Check(plan->operations[0].consumer == fixture.graph.ops[2].first_use);
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, *plan)));
}
void LongExpression() {
  // Exercise shallow paths, the first stack growth and deep iterative replay.
  for (const std::uint32_t count : {1U, 15U, 16U, 17U, 200U, 201U, 4096U}) {
    Fixture fixture;
    for (std::uint32_t i = 0; i < count; ++i)
      fixture.Add(analysis::ValueUnary{analysis::UnaryOperator::kLogicalNot}, true,
          {{analysis::OperandRole::kInput, analysis::ValueId{i}}});
    fixture.Return({count});
    auto plan = fixture.Plan();
    for (std::uint32_t i = 0; i < count; ++i)
      Check(plan.operations[i].kind == EvaluationKind::kInline);
    Check(plan.operations.back().kind == EvaluationKind::kRoot);
    Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
    plan.operations.front().consumer.reset();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)));
  }
}
void PredicateReads() {
  Fixture fixture;
  fixture.Read();
  fixture.Add(analysis::ValueUnary{analysis::UnaryOperator::kFalseOrZero}, true,
      {{analysis::OperandRole::kInput, analysis::ValueId{1}}});
  fixture.Return({2});
  auto plan = fixture.Plan();
  Check(plan.operations[0].temporary == TemporaryReason::kPredicateSnapshot);
  Check(plan.operations[1].kind == EvaluationKind::kInline);
  plan.operations[0] = {EvaluationKind::kInline, fixture.graph.ops[1].first_use, {}};
  const auto failure = std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan));
  Check(failure == EvaluationError::kOwnership);
  Check(failure.evaluation.obligation == EvaluationObligation::kInlineConsumer);
  Check(failure.evaluation.location.operation == analysis::OpId{0});
  Check(failure.evaluation.actual_consumer == fixture.graph.ops[1].first_use);
  Check(failure.evaluation.actual_owner && failure.evaluation.actual_owner->operation == analysis::OpId{1});
}
void CallOrder(bool reverse, bool barrier) {
  Fixture fixture;
  fixture.Read(); fixture.Read();
  if (barrier) fixture.Write();
  const auto call = fixture.Add(analysis::ValueInvoke{analysis::InvokeReceiver::kUndefined, 1}, true,
      {{analysis::OperandRole::kCallee, analysis::ValueId{reverse ? 2U : 1U}},
       {analysis::OperandRole::kArgument, analysis::ValueId{reverse ? 1U : 2U}}},
      analysis::LanguageEffect::kUserCode);
  fixture.Return({3});
  auto plan = fixture.Plan();
  Check(plan.operations[call.value].kind == EvaluationKind::kInline);
  Check(plan.operations[0].kind == (reverse || barrier ? EvaluationKind::kRoot : EvaluationKind::kInline));
  Check(plan.operations[1].kind == (barrier ? EvaluationKind::kRoot : EvaluationKind::kInline));
  if (barrier) {
    const analysis::UseId callee{fixture.graph.ops[call.value].first_use.value};
    plan.operations[reverse ? 1 : 0] = {EvaluationKind::kInline, callee, {}};
    Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) == EvaluationError::kOrder);
  }
}
void SharedAndUnusedCalls() {
  Fixture fixture;
  fixture.Add(analysis::ValueInvoke{analysis::InvokeReceiver::kUndefined, 0}, true,
      {{analysis::OperandRole::kCallee, analysis::ValueId{0}}}, analysis::LanguageEffect::kUserCode);
  fixture.Add(analysis::ValueBinary{analysis::BinaryOperator::kStrictEqual}, true,
      {{analysis::OperandRole::kLeft, analysis::ValueId{1}},
       {analysis::OperandRole::kRight, analysis::ValueId{1}}});
  fixture.Return({2});
  const auto plan = fixture.Plan();
  Check(plan.operations[0].kind == EvaluationKind::kPredicateSnapshot &&
        plan.operations[0].temporary == TemporaryReason::kMultipleUses);
  Fixture unused;
  unused.Add(analysis::ValueConstruct{0}, true,
      {{analysis::OperandRole::kConstructor, analysis::ValueId{0}}}, analysis::LanguageEffect::kUserCode);
  unused.Return({0});
  const auto kept = unused.Plan();
  Check(kept.operations[0].kind == EvaluationKind::kRoot && !kept.operations[0].temporary);
}
void CallRanges() {
  for (const auto count : {200U, 201U, 4096U}) {
    Fixture fixture;
    using Operand = std::pair<analysis::OperandRole, analysis::ValueOperand>;
    std::vector<Operand> operands{{analysis::OperandRole::kCallee, analysis::ValueId{0}},
                                 {analysis::OperandRole::kReceiver, analysis::ValueId{0}}};
    operands.insert(operands.end(), count, {analysis::OperandRole::kArgument, analysis::ValueId{0}});
    fixture.Add(analysis::ValueInvoke{analysis::InvokeReceiver::kExplicit, count}, true,
                std::span<const Operand>(operands), analysis::LanguageEffect::kUserCode);
    fixture.Return({1});
    const auto plan = fixture.Plan();
    Check(plan.operations[0].kind == EvaluationKind::kInline);
    constexpr std::uint64_t kWorkPerUseBound = 128;
    fixture.graph.uses[2].role = analysis::OperandRole::kReceiver;
    Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) == EvaluationError::kInvalidGraph);
  }
}
void ComputedStore(bool key_follows_rhs) {
  using namespace analysis;
  Fixture fixture;
  fixture.Read();
  fixture.Read();
  const auto key = key_follows_rhs ? ValueId{2} : ValueId{1};
  const auto rhs = key_follows_rhs ? ValueId{1} : ValueId{2};
  const auto write = fixture.Add(ValuePropertyWrite{}, false,
      {{OperandRole::kBase, ValueId{0}}, {OperandRole::kKey, key},
       {OperandRole::kStoredValue, rhs}}, LanguageEffect::kHeapWrite | LanguageEffect::kUserCode);
  fixture.Return(rhs);
  auto plan = fixture.Plan();
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  if (!key_follows_rhs) {
    Check(plan.operations[0].kind == EvaluationKind::kInline &&
        plan.operations[1].kind == EvaluationKind::kInline);
    return;
  }
  Check(plan.operations[0].kind == EvaluationKind::kRoot);
  constexpr std::uint32_t kKeyOperand = 1;
  constexpr std::uint32_t kStoredOperand = 2;
  plan.operations[1] = {EvaluationKind::kInline,
      UseId{fixture.graph.ops[write.value].first_use.value + kKeyOperand}, {}};
  plan.operations[0] = {EvaluationKind::kInline,
      UseId{fixture.graph.ops[write.value].first_use.value + kStoredOperand}, {}};
  Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) == EvaluationError::kOrder);
}
void GlobalReads() {
  for (const auto lookup : {analysis::GlobalLookup::kName, analysis::GlobalLookup::kVar}) {
    Fixture fixture;
    fixture.Add(analysis::ValueGlobalRead{lookup, {0}}, true, {});
    fixture.Write();
    fixture.Return({1});
    const auto plan = fixture.Plan();
    Check(OrderedEvaluation(fixture.graph.ops[0]));
    Check(plan.operations[0].kind == EvaluationKind::kRoot);
    Check(plan.operations[0].temporary == TemporaryReason::kEffectSnapshot);
    auto forged = plan;
    forged.operations[0] = {EvaluationKind::kInline, fixture.graph.ops.back().first_use, {}};
    Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)) == EvaluationError::kOrder);
    Fixture unused;
    unused.Add(analysis::ValueGlobalRead{lookup, {0}}, true, {});
    unused.Return({0});
    const auto kept = unused.Plan();
    Check(kept.operations[0].kind == EvaluationKind::kRoot && !kept.operations[0].temporary);
  }
}
}  // namespace

void DecodedClassCreation() {
  using namespace abcd;
  using namespace abcd::analysis;
  using namespace abcd::source;
  for (const auto profile : {abc::ProfileId::kDynamic1202,
      abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    for (const auto parent : {abc::Opcode::kLDHOLE, abc::Opcode::kLDNULL, abc::Opcode::kLDUNDEFINED}) {
      const auto body = test::Body({static_cast<std::uint8_t>(parent),
          static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
          static_cast<std::uint8_t>(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8),
          0, 7, 0, 9, 0, 2, 0, 0,
          static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
      const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, 1));
      const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, 1, 0));
      const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 0, {false, false, false, false}));
      auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
      test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
      const auto planned = BuildEvaluationPlan(graph);
      test::Check(std::holds_alternative<EvaluationPlan>(planned));
      const auto& plan = std::get<EvaluationPlan>(planned);
      test::Check(plan.operations[2].kind == EvaluationKind::kInline);
      test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
    }
  }
}
void UnobservedAccumulator(unsigned count) {
  Fixture fixture;
  auto& graph = fixture.graph;
  graph.values[0].origin = analysis::EntryDefinition{analysis::UnknownEntry{analysis::Accumulator{}}};
  graph.values[0].domain = analysis::ValueKinds::Unknown();
  auto value = analysis::ValueId{0};
  for (unsigned i = 0; i < count; ++i) {
    const auto copy = fixture.Add(analysis::ValueCopy{}, true, {{analysis::OperandRole::kInput, value}});
    value = *graph.ops[copy.value].result;
    graph.values[value.value].domain = graph.values[0].domain;
  }
  const auto hole = fixture.Add(analysis::ValueHole{}, true, {});
  const auto sentinel = *graph.ops[hole.value].result;
  graph.values[sentinel.value].domain = analysis::ValueKinds::Hole();
  const auto cls = fixture.Add(analysis::ValueClassCreation{{7}, {9}, 2, 0}, true,
      {{analysis::OperandRole::kHeritage, sentinel}},
      analysis::LanguageEffect::kAllocation | analysis::LanguageEffect::kUserCode);
  graph.uses[graph.ops[cls.value].first_use.value].purpose = analysis::ReadPurpose::kProtocol;
  graph.blocks = {{{0}, static_cast<std::uint32_t>(graph.ops.size()), {0}, 0}};
  Check(std::holds_alternative<HoleProtocol>(AnalyzeHoleProtocol(graph)));
  graph.values.front().origin = analysis::EntryDefinition{analysis::UnknownEntry{abc::RegisterId{0}}};
  Check(std::get<HoleProtocolError>(AnalyzeHoleProtocol(graph)) == HoleProtocolError::kEscape);
  graph.values.front().origin = analysis::EntryDefinition{analysis::UnknownEntry{analysis::Accumulator{}}};
  fixture.Return(value);
  graph.blocks.front().op_count++;
  Check(std::get<HoleProtocolError>(AnalyzeHoleProtocol(graph)) == HoleProtocolError::kEscape);
}

void ClassCreation(unsigned count, bool absent, bool barrier) {
  Fixture fixture;
  if (absent) {
    fixture.Add(analysis::ValueHole{}, true, {});
    fixture.graph.values[1].domain = analysis::ValueKinds::Hole();
  } else fixture.Read();
  const auto effects = analysis::LanguageEffect::kAllocation | analysis::LanguageEffect::kUserCode;
  analysis::OpId last;
  for (unsigned i = 0; i < count; ++i) {
    last = fixture.Add(analysis::ValueClassCreation{{7}, {9}, 2, 0}, true,
        {{analysis::OperandRole::kHeritage, analysis::ValueId{1}}}, effects);
    fixture.graph.uses[fixture.graph.ops[last.value].first_use.value].purpose = analysis::ReadPurpose::kProtocol;
  }
  if (barrier) fixture.Write();
  fixture.Return(*fixture.graph.ops[last.value].result);
  const auto plan = fixture.Plan();
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  Check(plan.holes.has_value() == absent);
  for (unsigned i = 1; i <= count; ++i)
    Check(plan.operations[i].kind == (i == count && !barrier ? EvaluationKind::kInline : EvaluationKind::kRoot));
  if (barrier) {
    auto forged = plan;
    forged.operations[last.value] = {EvaluationKind::kInline, fixture.graph.ops.back().first_use, {}};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
  }
  auto& use = fixture.graph.uses[fixture.graph.ops[last.value].first_use.value];
  use.purpose = analysis::ReadPurpose::kOperand;
  Check(std::holds_alternative<EvaluationFailure>(BuildEvaluationPlan(fixture.graph)));
  use.purpose = analysis::ReadPurpose::kProtocol;
  use.role = analysis::OperandRole::kInput;
  Check(std::holds_alternative<EvaluationFailure>(BuildEvaluationPlan(fixture.graph)));
  use.role = analysis::OperandRole::kHeritage;
  fixture.graph.values[1].domain = analysis::ValueKinds::Language().Join(analysis::ValueKinds::Hole());
  Check(std::holds_alternative<EvaluationFailure>(BuildEvaluationPlan(fixture.graph)));
  fixture.graph.values[1].domain = analysis::ValueKinds::Hole();
  // A missing extends clause never permits the sentinel to escape as a return.
  use.role = analysis::OperandRole::kReturnValue;
  fixture.graph.ops[last.value].operation = analysis::ValueReturn{};
  Check(std::get<HoleProtocolError>(AnalyzeHoleProtocol(fixture.graph)) == HoleProtocolError::kEscape);
  EvaluationInputSite site;
  Check(std::get<HoleProtocolError>(AnalyzeHoleProtocol(fixture.graph, &site)) == HoleProtocolError::kEscape);
  if (absent) {
    Check(site.check == EvaluationInputCheck::kHoleUse && site.operation == last);
    Check(site.use == fixture.graph.ops[last.value].first_use);
  } else {
    // This variant forges Hole on a member-read result; transport rejects
    // the producer before it can reach the later sentinel-use census.
    Check(site.check == EvaluationInputCheck::kHoleTransport && site.operation == analysis::OpId{0});
    Check(site.value == analysis::ValueId{1} && !site.use);
  }

}
// Supply the snapshot links directly to isolate compression from discovery.
void SnapshotAliasChains() {
  using analysis::ValueId;
  for (const unsigned n : {4U, 200U, 201U, 4096U}) {
    Fixture fixture;
    for (unsigned i = 0; i < n; ++i) fixture.Read();
    fixture.Return(ValueId{n});
    auto& graph = fixture.graph;
    graph.blocks = {{{0}, static_cast<std::uint32_t>(graph.ops.size()), {0}, 0}};
    std::vector<std::optional<ValueId>> links(n + 1);
    for (unsigned i = 1; i < n; ++i) links[i] = ValueId{i + 1};
    const auto check = [&](bool cyclic) {
      EvaluationPlan plan{graph.revision, graph.cfg_revision};
      plan.operations.resize(graph.ops.size());
      const auto built = BuildEvaluationAliases(graph, plan, nullptr, links);
      if (cyclic) {
        Check(std::get<EvaluationFailure>(built) == EvaluationError::kOwnership);
        return;
      }
      Check(std::holds_alternative<EvaluationAliasesBuilt>(built));
      Check(plan.aliases.front() == ValueId{0});
      for (unsigned i = 1; i <= n; ++i) Check(plan.aliases[i] == ValueId{n});
    };
    check(false);
    links[n] = ValueId{n / 2};
    check(true);
    links[n] = ValueId{n - 1};
    check(true);
    links[n].reset();
    links[1] = ValueId{n / 2};
    check(false);
  }
}

int main() {
  SnapshotAliasChains();
  CheckedNormalPlan();
  ConstructorProtocol();
  // Import support must not authorize a made-up ordinary write expression.
  Check(!DescribeEvaluation(analysis::ValueDefineAccessor{}));
  analysis::ValueOp accessor{}; accessor.operation = analysis::ValueDefineAccessor{};
  Check(OrderedEvaluation(accessor));

  DecodedClassCreation();
  for (const auto count : {1U, 2U, 200U, 201U, 402U}) UnobservedAccumulator(count);
  for (const auto count : {1U, 200U, 201U, 402U})
    for (const bool absent : {false, true})
      for (const bool barrier : {false, true}) ClassCreation(count, absent, barrier);
  {
    Fixture fixture;
    fixture.Read();
    fixture.Add(analysis::ValueDebugger{}, false, {});
    fixture.Return({1});
    auto plan = fixture.Plan();
    // Even missing effect flags must not move a getter past the observation.
    Check(OrderedEvaluation(fixture.graph.ops[1]));
    Check(plan.operations[0].kind == EvaluationKind::kRoot);
    Check(plan.operations[0].temporary == TemporaryReason::kEffectSnapshot);
    Check(plan.operations[1].kind == EvaluationKind::kRoot);
    fixture.graph.phases.push_back({{0}, {0}, analysis::ExceptionPhase::kBefore, {}});
    Check(std::get<EvaluationFailure>(BuildEvaluationPlan(fixture.graph)) ==
        EvaluationError::kUnsupportedOperation);
    Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, plan)) ==
        EvaluationError::kUnsupportedOperation);
  }
  OrderedOperands(false); OrderedOperands(true);
  // Shape admission is not a callable-owner/self-scope publication proof.
  Check(DescribeEvaluation(analysis::ValueFrameFunction{}).has_value());
  Check(DescribeEvaluation(analysis::ValueGlobalObject{}).has_value());
  Check(DescribeEvaluation(analysis::ValueSymbolConstructor{}).has_value());
  Fixture self;
  self.Add(analysis::ValueFrameFunction{}, true, {});
  self.graph.blocks = {{{0}, 1, {0}, 0}};
  Check(OrderedEvaluation(self.graph.ops.front()));
  Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(self.graph)));
  Barrier(false); Barrier(true);
  SharedValue(); CrossBlock();
  for (const bool read_first : {false, true}) for (const bool barrier : {false, true}) {
    std::uint64_t previous_work = 0; std::uint32_t previous_count = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = NestedSharedValue(count, read_first, barrier);
      // Geometric input doubling must stay below quadratic work growth.
      if (previous_count && count <= 2 * previous_count) Check(work < 3 * previous_work);
      previous_work = work; previous_count = count;
    }
  }
  for (const bool internal : {false, true}) {
    std::uint64_t previous_work = 0; std::uint32_t previous_count = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = SharedReadHeap(count, internal);
      if (previous_count && count <= 2 * previous_count) Check(work < 3 * previous_work);
      previous_work = work; previous_count = count;
    }
  }
  LongExpression();
  PredicateReads();
  CallOrder(false, false); CallOrder(true, false);
  CallOrder(false, true); CallOrder(true, true);
  SharedAndUnusedCalls(); CallRanges();
  GlobalReads();
  ComputedStore(false); ComputedStore(true);
  Fixture creation;
  creation.Add(analysis::ValueFunctionCreation{analysis::CreationKind::kFunction,
      {0}, 0, analysis::HomeObjectInput::kCurrentFunction, 0}, true, {});
  creation.graph.blocks = {{{0}, 1, {0}, 0}};
  Check(OrderedEvaluation(creation.graph.ops[0]));
  Check(std::get<EvaluationFailure>(BuildEvaluationPlan(creation.graph)) == EvaluationError::kOwnership);
  // Both are allocation leaves. Buffer syntax additionally requires resolved
  // properties and the independent tree operand/origin checks.
  Check(DescribeEvaluation(analysis::ValueObjectAllocation{}).has_value());
  Check(DescribeEvaluation(analysis::ValueObjectAllocation{abc::PoolIndex{0}}).has_value());
  for (const auto space : {analysis::ModuleSpace::kLocal, analysis::ModuleSpace::kExternal}) {
    const analysis::ValueModuleRead module{space, {0}};
    Check(DescribeEvaluation(module).has_value()); // A shape is not a module-binding proof.
    auto read = creation.graph.ops[0]; read.operation = module;
    Check(OrderedEvaluation(read));
  }
  const analysis::ValueOperation cells[]{analysis::ValueLexicalLoad{{{0}, {0}}},
      analysis::ValueLexicalStore{{{0}, {0}}}, analysis::ValueEnvironmentPush{1, {}},
      analysis::ValueEnvironmentPop{}, analysis::ValueCurrentEnvironment{}};
  for (const auto& operation : cells) {
    Check(DescribeEvaluation(operation).has_value() != IsEnvironmentState(operation));
    auto op = creation.graph.ops[0]; op.operation = operation;
    Check(OrderedEvaluation(op));
  }
}
