// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/phase_corridor.h"
#include "../../../src/source/phase_evaluation.h"
#include "../../../src/source/class_key_operands.h"
#include "analysis/ssa_fixture.h"
#include <iostream>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class Boundary { kShared, kEffect, kHandler, kMultiple, kAfterEffect, kAwaitMultiple,
                      kPhiInput, kPhiEffect, kPhiHandler, kPhiMultiple, kCatchCopies, kUniformCopies };
enum class Lookup { kRead, kCall, kChangedSnapshot, kThrowingArgument, kPureArgument };
std::uint64_t Run(unsigned splits, bool yield, Boundary boundary, bool consumer_event,
                  Lookup lookup = Lookup::kRead) {
  ValueProgram graph; EvaluationPlan plan; plan.flow = EvaluationFlow::kPhased;
  graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  const auto block = [&](std::optional<OpId> operation) {
    const auto id = static_cast<std::uint32_t>(graph.blocks.size());
    if (id) { graph.blocks.back().edge_count = 1; graph.edges.push_back({{id-1},{id},FlowEdgeKind::kFallthrough,0}); }
    graph.blocks.push_back({operation.value_or(OpId{static_cast<std::uint32_t>(graph.ops.size())}), operation ? 1U : 0U,
        {static_cast<std::uint32_t>(graph.edges.size())},0});
    graph.phases.push_back({{id},{id},ExceptionPhase::kBefore,operation});
  };
  const auto add = [&](ValueOperation operation, OperandRole role, ValueOperand input, bool effect) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    const ValueId value{static_cast<std::uint32_t>(graph.values.size())};
    const UseId use{static_cast<std::uint32_t>(graph.uses.size())};
    graph.values.push_back({OpResult{id},ValueKinds::Language(),{}});
    graph.ops.push_back({operation,{static_cast<std::uint32_t>(graph.blocks.size())},0,use,1,value,
      effect ? LanguageEffect::kUserCode : LanguageEffect::kNone,
      effect ? LanguageEffect::kUserCode : LanguageEffect::kNone,
      effect ? ExceptionalCompletion::kMayThrow : ExceptionalCompletion::kImpossible,{id.value}});
    graph.uses.push_back({id,role,ReadPurpose::kOperand,input,{},{},{},{}});
    if (const auto* operand = std::get_if<ValueId>(&input)) {
      auto& definition = graph.values[operand->value];
      graph.uses.back().next = definition.first_use;
      if (definition.first_use) graph.uses[definition.first_use->value].previous = use;
      definition.first_use = use;
    }
    if(effect)graph.exceptional_exits.push_back({id,{id.value},LanguageEffect::kUserCode,{}});
    plan.operations.push_back({EvaluationKind::kRoot,{},{}});block(id);return id;
  };
  const auto read = add(ValueNamedRead{{0}},OperandRole::kBase,ValueId{0},true);
  auto operand = read;
  if (lookup != Lookup::kRead) {
    const bool argument = lookup == Lookup::kThrowingArgument || lookup == Lookup::kPureArgument;
    std::optional<OpId> source;
    if (argument) {
      source = lookup == Lookup::kThrowingArgument
          ? add(ValueNamedRead{{1}}, OperandRole::kBase, ValueId{0}, true)
          : add(ValueUnary{UnaryOperator::kTypeOf}, OperandRole::kInput, ValueId{0}, false);
    }
    operand = add(ValueInvoke{InvokeReceiver::kExplicit, argument ? 1U : 0U}, OperandRole::kCallee,
        *graph.ops[read.value].result, true);
    const UseId receiver{static_cast<std::uint32_t>(graph.uses.size())};
    auto& base = graph.values[0];
    graph.uses.push_back({operand, OperandRole::kReceiver, ReadPurpose::kOperand,
        ValueId{0}, {}, {}, {}, {}});
    graph.uses.back().next = base.first_use;
    graph.uses[base.first_use->value].previous = receiver;
    base.first_use = receiver;
    ++graph.ops[operand.value].use_count;
    if (source) {
      const auto value = *graph.ops[source->value].result;
      graph.values[value.value].first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())};
      graph.uses.push_back({operand, OperandRole::kArgument, ReadPurpose::kOperand,
          value, {}, {}, {}, {}});
      ++graph.ops[operand.value].use_count;
    }
  }
  for(unsigned i=0;i<splits;++i)block({});
  if(boundary==Boundary::kEffect || boundary==Boundary::kPhiEffect)
    add(ValueNamedRead{{1}},OperandRole::kBase,ValueId{0},true);
  const auto suspension=add(yield ? ValueOperation{ValueYield{}} : ValueOperation{ValueAwait{}},
      OperandRole::kInput,*graph.ops[operand.value].result,true);
  if(boundary==Boundary::kHandler || boundary==Boundary::kPhiHandler)
    graph.exceptional_exits.back().handler=ValueHandler{{},{1}};
  for(unsigned i=0;i<splits;++i)block({});
  if(boundary==Boundary::kAfterEffect)add(ValueNamedRead{{1}},OperandRole::kBase,ValueId{0},true);
  auto after_input = *graph.ops[suspension.value].result;
  const bool phi = boundary == Boundary::kPhiInput || boundary == Boundary::kPhiEffect ||
      boundary == Boundary::kPhiHandler || boundary == Boundary::kPhiMultiple;
  if (phi) {
    // The original edge receives the resumed value. Inlined inputs still
    // execute before the suspension and require the same corridor proof.
    const ValueId phi{static_cast<std::uint32_t>(graph.values.size())};
    const UseId input{static_cast<std::uint32_t>(graph.uses.size())};
    graph.values.push_back({PhiDefinition{{static_cast<std::uint32_t>(graph.blocks.size())}},
        ValueKinds::Language(), {}});
    graph.uses.push_back({phi, OperandRole::kPhiInput, ReadPurpose::kOperand,
        after_input, IncomingKey{EdgeId{static_cast<std::uint32_t>(graph.edges.size())}}, {}, {}, {}});
    graph.values[after_input.value].first_use = input;
    plan.operations[suspension.value] = {EvaluationKind::kPhiInput, input, {}};
    after_input = phi;
  }
  const auto after = consumer_event
      ? add(ValueNamedRead{{2}}, OperandRole::kBase, after_input, true)
      : add(ValueUnary{UnaryOperator::kTypeOf}, OperandRole::kInput, after_input, false);
  if(boundary==Boundary::kMultiple || boundary==Boundary::kPhiMultiple)
    add(ValueUnary{UnaryOperator::kTypeOf},OperandRole::kInput,*graph.ops[read.value].result,false);
  if(boundary==Boundary::kAwaitMultiple)add(ValueUnary{UnaryOperator::kTypeOf},OperandRole::kInput,*graph.ops[suspension.value].result,false);
  const bool staged = boundary == Boundary::kCatchCopies || boundary == Boundary::kUniformCopies;
  if (staged) {
    plan.phis.emplace(); plan.exceptions.emplace();
    plan.exceptions->slots.push_back({{}, {0}});
    if (boundary == Boundary::kUniformCopies) plan.exception_stage_domain = ExceptionStageDomain::kUniform;
    for (const auto& exit : graph.exceptional_exits) {
      const auto copy = static_cast<std::uint32_t>(plan.phis->copies.size());
      plan.phis->copies.push_back({{0}, lookup == Lookup::kChangedSnapshot && exit.op == read ? SpecialValue::kTrue : SpecialValue::kFalse});
      plan.phis->projection.push_back(PhiCopyUse::kRetained);
      plan.phis->bundles.push_back({IncomingKey{MethodEntryKey{}}, copy, 1, {}, {}});
      plan.exceptions->placements.push_back(ThrowCopies{{}, exit.op, {}});
      plan.exceptions->staging.push_back(CatchSlotId{0});
    }
  }
  if (lookup != Lookup::kRead) {
    PhaseCorridors corridors(graph, plan);
    return corridors.FuseSemantics(operand, suspension, graph.ops[suspension.value].first_use).has_value();
  }
  const auto built=BuildPhaseExpressions(graph, plan, ClassKeyOperands(graph, plan));
  test::Check(std::holds_alternative<PhaseEvaluationCost>(built));
  const bool inline_read = boundary == Boundary::kShared || boundary == Boundary::kAfterEffect ||
      boundary == Boundary::kAwaitMultiple || boundary == Boundary::kPhiInput || staged;
  test::Check(plan.operations[read.value].kind==(inline_read ? EvaluationKind::kInline : EvaluationKind::kRoot));
  const bool needs_local_form = boundary == Boundary::kCatchCopies ||
      (yield && boundary == Boundary::kUniformCopies);
  const bool inline_suspension = consumer_event && boundary != Boundary::kHandler &&
      boundary != Boundary::kAfterEffect && boundary != Boundary::kAwaitMultiple &&
      !phi && !needs_local_form;
  const auto expected = phi ? EvaluationKind::kPhiInput :
      inline_suspension ? EvaluationKind::kInline : EvaluationKind::kRoot;
  test::Check(plan.operations[suspension.value].kind == expected);
  test::Check(std::holds_alternative<PhaseEvaluationCost>(VerifyPhaseExpressions(graph, plan)));
  const auto after_use = graph.ops[after.value].first_use;
  if (inline_suspension) {
    test::Check(plan.operations[suspension.value].consumer == after_use);
    if (boundary == Boundary::kUniformCopies) {
      // Original catch copies must stay at the original throw site.
      auto local_staging = plan;
      local_staging.exception_stage_domain = ExceptionStageDomain::kOriginal;
      test::Check(std::holds_alternative<EvaluationFailure>(
          VerifyPhaseExpressions(graph, local_staging)));
    }
    if (yield) {
      auto explicit_cleanup = graph;
      auto& origin = std::get<ValueYield>(explicit_cleanup.ops[suspension.value].operation).origin;
      auto changed = origin.Get();
      changed.return_route.emplace();
      origin = changed;
      test::Check(!std::get<ValueYield>(graph.ops[suspension.value].operation).origin.Get().return_route);
      test::Check(std::holds_alternative<EvaluationFailure>(
          VerifyPhaseExpressions(explicit_cleanup, plan)));
    }
  } else {
    auto moved = plan;
    moved.operations[suspension.value] = {EvaluationKind::kInline, after_use, {}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhaseExpressions(graph, moved)));
  }
  // A fabricated fusion across an intervening effect, handler change or extra
  // observation must fail the independent interval/identity/catch equations.
  if(!inline_read) {
    auto altered=plan;altered.operations[read.value]={EvaluationKind::kInline,graph.ops[suspension.value].first_use,{}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhaseExpressions(graph,altered)));
  }
  return plan.operations.size();
}
}
int main() {
  test::Check(Run(0, false, Boundary::kShared, true, Lookup::kCall));
  test::Check(Run(0, false, Boundary::kUniformCopies, true, Lookup::kCall));
  test::Check(!Run(0, false, Boundary::kUniformCopies, true, Lookup::kChangedSnapshot));
  test::Check(Run(0, false, Boundary::kShared, true, Lookup::kThrowingArgument));
  test::Check(Run(0, false, Boundary::kUniformCopies, true, Lookup::kPureArgument));
  test::Check(!Run(0, false, Boundary::kUniformCopies, true, Lookup::kThrowingArgument));
  AwaitRegion region{};
  region.continuation = {23};
  const auto copied = [&] {
    AwaitValue instruction{Accumulator{}, region};
    ValueAwait value{instruction.origin};
    test::Check(&instruction.origin.Get() == &value.origin.Get());
    return value;
  }();
  test::Check(copied == ValueAwait{region});
  region.continuation = {24};
  test::Check(copied != ValueAwait{region} && copied.origin.Get().continuation.value == 23);
  YieldRegion yielded{};
  yielded.return_route.emplace();
  ValueYield original{yielded};
  test::Check(original == ValueYield{yielded});
  yielded.return_route.reset();
  test::Check(original != ValueYield{yielded});
  unsigned cases=0;
  for(bool consumer_event:{false,true})for(bool yield:{false,true})for(auto boundary:{Boundary::kShared,Boundary::kEffect,Boundary::kHandler,Boundary::kMultiple,Boundary::kAfterEffect,Boundary::kAwaitMultiple,Boundary::kPhiInput,Boundary::kPhiEffect,Boundary::kPhiHandler,Boundary::kPhiMultiple,Boundary::kCatchCopies,Boundary::kUniformCopies}) {
    std::uint64_t previous=0;
    for(unsigned splits:{0U,1U,200U,201U,400U,800U}) {
      const auto work=Run(splits,yield,boundary,consumer_event);
      if(splits>=400)test::Check(work<3*previous);
      previous=work;++cases;
    }
  }
  std::cout<<cases<<" suspension operand forests; effect/catch/use mutations rejected\n";
}
