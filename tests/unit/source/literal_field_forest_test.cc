// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/literal_field_forest.h"

#include <iostream>

#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/phase_corridor.h"
#include "abcd/analysis/exception_captures.h"
#include "analysis/ssa_fixture.h"
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
enum class FieldValue { kConstructor, kSeparateSnapshot, kDefinitionSnapshot };
ValueProgram Graph(unsigned count, bool copies = false, bool split = false,
                   bool escape = false, bool rename = false, bool chained = false, bool prefixed = false,
                   FieldValue field_value = FieldValue::kConstructor) {
  std::vector<std::uint8_t> code;
  const auto op = [&](abc::Opcode o) {
    const auto n = static_cast<std::uint16_t>(o);
    code.push_back(n);
    if (n > UINT8_MAX) code.push_back(n >> 8);
  };
  const auto reg = [&](unsigned r) {
    return static_cast<std::uint8_t>(rename && r < 2 ? 1 - r : r);
  };
  const auto load = [&](unsigned r) {
    op(abc::Opcode::kLDA_V8);
    code.push_back(reg(r));
  };
  const auto save = [&](unsigned r) {
    op(abc::Opcode::kSTA_V8);
    code.push_back(reg(r));
  };
  const auto jump = [&](abc::Opcode o) {
    const auto at = code.size();
    op(o);
    code.insert(code.end(), 4, 0);
    return at;
  };
  const auto bind = [&](std::size_t at) {
    const auto delta = static_cast<std::uint32_t>(code.size() - at);
    for (unsigned j = 0; j < 4; ++j) code[at + 1 + j] = delta >> (8 * j);
  };
  const bool separate_snapshot = field_value != FieldValue::kConstructor;
  if (separate_snapshot) {
    load(9);
    save(4);
  }
  load(9);
  op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
  code.insert(code.end(), {0, 0, 0});
  save(0);
  if (prefixed) {
    load(11);
    op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
    code.insert(code.end(), {0, 0, 0});
    save(6);
  }
  op(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);
  code.insert(code.end(), {0, 0, 0});
  save(1);
  for (unsigned i = 0; i < count; ++i) {
    load(11);
    op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
    code.insert(code.end(), {0, 0, 0});
    save(2);
    if (separate_snapshot) {
      // The getter sees the incoming snapshot. Only its false arm changes
      // the state observed by the field value's later conversion.
      op(abc::Opcode::kISTRUE);
      const auto no = jump(abc::Opcode::kJEQZ_IMM32);
      load(2);
      save(3);
      const auto done = jump(abc::Opcode::kJMP_IMM32);
      bind(no);
      load(10);
      save(4);
      op(abc::Opcode::kLDAI_IMM32);
      code.insert(code.end(), {1, 0, 0, 0});
      save(3);
      bind(done);
      load(11);
      op(abc::Opcode::kADD2_IMM8_V8);
      code.insert(code.end(), {0, 3});
      if (field_value == FieldValue::kDefinitionSnapshot) {
        save(5);
        load(9);
        save(4);
        load(5);
      }
    } else {
      for (unsigned arg = 0; arg < 2; ++arg) {
        load(10);
        op(abc::Opcode::kISTRUE);
        const auto no = jump(abc::Opcode::kJEQZ_IMM32);
        op(abc::Opcode::kLDAI_IMM32);
        code.insert(code.end(), {1, 0, 0, 0});
        const auto done = jump(abc::Opcode::kJMP_IMM32);
        bind(no);
        op(abc::Opcode::kLDAI_IMM32);
        code.insert(code.end(), {2, 0, 0, 0});
        bind(done);
        save(3 + arg);
      }
      op(abc::Opcode::kNEWOBJRANGE_IMM8_IMM8_V8);
      code.insert(code.end(), {0, 3, 2});
    }
    if (copies) {
      save(5);
      load(5);
    }
    if (split) {
      op(abc::Opcode::kJMP_IMM8);
      code.push_back(2);
    }
    op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8);
    code.insert(code.end(), {0, 0, 0, reg(1)});
    if (escape) {
      load(11);
      op(abc::Opcode::kCALLARG1_IMM8_V8);
      code.insert(code.end(), {0, reg(1)});
    }
  }
  load(1);
  save(5);
  load(0);
  if (prefixed) {
    op(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8);
    code.insert(code.end(), {0, 9, 6, 5});
  } else {
    op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);
    code.insert(code.end(), {0, 9, 5});
  }
  if (chained) {
    save(5);
    op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
    code.insert(code.end(), {0, 0, 0});
    op(abc::Opcode::kCALLTHIS0_IMM8_V8);
    code.insert(code.end(), {0, reg(5)});
  }
  op(abc::Opcode::kRETURN);
  const auto handler = static_cast<std::uint32_t>(code.size());
  if (separate_snapshot) load(4);
  op(abc::Opcode::kRETURN);
  auto body = test::Body(code);
  abc::TryRegion region;
  region.offset = {0};
  region.length = handler;
  region.handler_count = 1;
  abc::CatchHandler caught;
  caught.offset = {handler};
  caught.length = static_cast<std::uint32_t>(code.size()) - handler;
  body.tries.push_back(region);
  body.handlers.push_back(caught);
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(6, 6, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));

  const auto ssa =
      std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  const auto env =
      std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures =
      std::get<ExceptionCaptures>(PlanExceptionCaptures(flow, env));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& v = ssa.Values()[i];
    const auto* r = std::get_if<abc::RegisterId>(&v.slot);
    if (std::holds_alternative<MethodEntry>(v.origin) && r &&
        r->value >= frame.locals)
      entries.push_back(
          {{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }

  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, entries, PendingExceptionValues::kLanguage,
      captures.loads, {}, CallResultValues::kLanguage,
      FrameReceiver::kUnknown, ArithmeticSemantics::kSourceNumeric));
  const auto proof = std::get<ExceptionInputProof>(
      VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  return std::get<ValueProgram>(ImportPhasedValues(input));
}
void SeparateFieldPredicateSnapshot() {
  for (const bool copies : {false, true}) {
    const auto graph = Graph(1, copies, false, false, false, false, false, FieldValue::kSeparateSnapshot);
    const auto built = BuildPhasedEvaluationPlan(graph);
    const auto* plan = std::get_if<EvaluationPlan>(&built);
    test::Check(plan && plan->literals);
    const auto witness = std::ranges::find_if(plan->phase_selections, [&](const auto& selected) {
      return selected.prefix_dispatch && IsStagedLiteral(&*plan->literals, selected.execution);
    });
    test::Check(witness != plan->phase_selections.end());
    PhaseCorridors corridor(graph, *plan);
    test::Check(corridor.SameDispatch(*witness->prefix_dispatch, witness->execution));
    test::Check(!corridor.SameCatch(*witness->prefix_dispatch, witness->execution));
    test::Check(corridor.KeepsOriginalSave(*witness->prefix_dispatch, plan->exception_emission));
    test::Check(witness->stages_literal_operand);
    const auto tail = witness->Consumer();
    test::Check(plan->exception_emission.entries.size() == graph.ops.size());
    const auto group = plan->exception_emission.entries[tail.value];
    test::Check(group.has_value());
    const auto& stage = plan->exception_emission.groups[*group];
    test::Check(stage.root == tail && stage.entry == tail && stage.position == StagePosition::kAfterOperands);
    test::Check(std::ranges::any_of(plan->exception_emission.coverage, [&](const auto& copy) {
      return copy.operation == witness->execution && copy.group == *group;
    }));
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, *plan)));
    auto forged = *plan;
    forged.phase_selections[witness - plan->phase_selections.begin()].prefix_dispatch = witness->execution;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    forged = *plan;
    forged.exception_emission.groups[*group].position = StagePosition::kPrefix;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
  }
  const auto distinct = Graph(1, false, false, false, false, false, false, FieldValue::kDefinitionSnapshot);
  const auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(distinct));
  const auto operation = [&](auto kind) {
    const auto at = std::ranges::find_if(distinct.ops, [&](const auto& op) {
      return std::holds_alternative<decltype(kind)>(op.operation);
    });
    test::Check(at != distinct.ops.end());
    return OpId{static_cast<std::uint32_t>(at - distinct.ops.begin())};
  };
  const auto eager = operation(ValueBinary{}), field = operation(ValueOwnWrite{});
  PhaseCorridors corridor(distinct, plan);
  test::Check(corridor.SameDispatch(eager, field) && !corridor.SameCatch(eager, field));
  test::Check(std::ranges::none_of(plan.phase_selections, &PhaseSelectionOperand::stages_literal_operand));
}
void StatementBranchesStayOutOfFieldPrefixes() {
  // Both constructor arguments select a value inside one object field.
  // Statement placement already emits each branch as an if. The getter
  // still needs its field prefix, but neither branch may run there again.
  const auto graph = Graph(1);
  const auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(
      graph, IncomingCells::kReject, {}, {}, {}, {}, ClosureWrites::kUnknown,
      {}, {}, nullptr, nullptr, {}, {}, {}, {}, PhaseSelectionPlacement::kStatements));
  test::Check(plan.phase_selections.empty());
  const auto& fields = plan.literal_fields;
  test::Check(fields.objects.size() == 1 && !fields.prefixes.empty());
  test::Check(fields.prefix_fields.size() == graph.ops.size());
  unsigned branches = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!std::holds_alternative<ValueBranch>(graph.ops[i].operation)) continue;
    ++branches;
    test::Check(!fields.prefix_fields[i]);
  }
  test::Check(branches == 2);
  for (const auto id : fields.prefixes)
    test::Check(!std::holds_alternative<ValueBranch>(graph.ops[id.value].operation));
  VerifyLiteralFieldForests(graph, plan);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, plan)));
}
auto Run(unsigned count, bool copies = false, bool split = false,
         bool rename = false, bool chained = false, bool prefixed = false) {
  const auto graph = Graph(count, copies, split, false, rename, chained, prefixed);
  // This intentionally large synthetic method includes all independent
  // planning/verifier passes in one cumulative allowance. The exact field
  // proof boundaries below are measured separately; production defaults stay
  // unchanged and refuse when that allowance is exhausted.
  const auto built = BuildPhasedEvaluationPlan(graph);
  if (const auto* e = std::get_if<EvaluationFailure>(&built)) {
    std::cerr << "plan error " << unsigned(e->kind) << " count" << count
              << '\n';
    std::abort();
  }
  const auto& plan = std::get<EvaluationPlan>(built);
  if (!split) {
    // Direct operands already own this interval. Verify the allocation's
    // final definition and the call plan without requiring a second forest.
    test::Check(plan.literal_fields.objects.empty());
    test::Check(plan.literals && plan.literals->objects.size() == 1);
    const auto& object = plan.literals->objects.front();
    test::Check(plan.logical_objects.size() == graph.ops.size());
    test::Check(plan.logical_objects[object.allocation.value] ==
        plan.literals->definitions[object.first + object.count - 1]);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, plan)));
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, plan)));
    auto forged = plan;
    forged.logical_objects[object.allocation.value] = object.allocation;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    return std::pair<std::size_t, std::uint64_t>{0, graph.ops.size()};
  }
  test::Check(plan.literal_fields.objects.size() == 1);
    VerifyLiteralFieldForests(graph, plan);
  const auto reject = [&](const auto& changed) {
    bool no = false;
    try {
      VerifyLiteralFieldForests(graph, changed);
    } catch (const EvaluationFailure& failure) {
      no = failure.kind == EvaluationError::kOwnership &&
           failure.evaluation.obligation == EvaluationObligation::kProjection;
    } catch (EvaluationError) {
      no = true;
    }
    test::Check(no);
  };
  auto changed = plan;
  changed.literal_fields.objects.front().allocation.value = UINT32_MAX;
  reject(changed);
  changed = plan;
  changed.literal_fields.objects.front().argument.value++;
  reject(changed);
  changed = plan;
  changed.literal_fields.objects.front().callee.value++;
  reject(changed);
  changed = plan;
  changed.literal_fields.objects.front().call.value++;
  reject(changed);
  changed = plan;
  test::Check(!changed.literal_fields.prefixes.empty());
  changed.literal_fields.prefixes.push_back(
      changed.literal_fields.prefixes.front());
  reject(changed);
  changed = plan;
  changed.literal_fields.prefixes.front().value++;
  reject(changed);
  if (plan.literal_fields.prefixes.size() > 1) {
    changed = plan;
    std::reverse(changed.literal_fields.prefixes.begin(),
                 changed.literal_fields.prefixes.end());
    reject(changed);
  }
  if (count == 1) {
    changed = plan;
    const auto& object = changed.literals->objects.front();
    if (object.count > 1) {
      std::swap(changed.literals->definitions[object.first],
                changed.literals->definitions[object.first + 1]);
      reject(changed);
    }
    changed = plan;
    changed.literal_fields
        .members[changed.literal_fields.prefixes.front().value]
        .reset();
    reject(changed);
    auto wrong_catch = graph;
    bool changed_catch = false;
    for (auto& exit : wrong_catch.exceptional_exits)
      if (plan.literal_fields.members[exit.op.value] && exit.handler) {
        exit.handler.reset();
        changed_catch = true;
        break;
      }
    test::Check(changed_catch);
    bool caught = false;
    try {
      VerifyLiteralFieldForests(wrong_catch, plan);
    } catch (const EvaluationFailure& failure) {
      caught = failure.kind == EvaluationError::kOwnership &&
               failure.evaluation.obligation == EvaluationObligation::kProjection;
    } catch (EvaluationError) {
      caught = true;
    }
    test::Check(caught);
  }
  return std::pair<std::size_t, std::uint64_t>{graph.edges.size(), graph.ops.size()};
}
}  // namespace
int main() {
  StatementBranchesStayOutOfFieldPrefixes();
  SeparateFieldPredicateSnapshot();
  Run(1);
  Run(1, true);
  Run(1, false, true);
  Run(1, true, true, true);
  Run(1, false, false, false, true);
  Run(1, true, true, true, true);
  Run(1, false, false, false, false, true);
  Run(1, true, true, true, true, true);
  std::pair<std::size_t, std::uint64_t> previous{};
  std::uint64_t previous_operand_work = 0;
  for (unsigned n : {200U, 201U, 400U, 800U}) {
    const auto operand_work = Run(n, false, false, false, true, true).second;
    const auto cost = Run(n, false, true, false, true, true);
    if (n > 200)
      test::Check(cost.first < 3 * previous.first &&
                  cost.second < 3 * previous.second &&
                  operand_work < 3 * previous_operand_work);
    previous = cost;
    previous_operand_work = operand_work;
  }
  const auto escaped = Graph(1, false, false, true);
  const auto plan = BuildPhasedEvaluationPlan(escaped);
  if (const auto* value = std::get_if<EvaluationPlan>(&plan))
    test::Check(value->literal_fields.objects.empty());
}
