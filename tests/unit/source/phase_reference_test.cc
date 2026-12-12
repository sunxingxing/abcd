// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/phase_evaluation.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/class_key_operands.h"
#include "../../../src/source/evaluation_aliases.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/exception_locals.h"

#include <string_view>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class Corridor {
  kPure, kEffect, kJump, kBranch, kChangedCatch, kStableCatch, kWrongReceiver, kDuplicate,
  kArgument, kArguments, kReversedArguments, kHandlerChange, kTypeofArgument,
  kClosure, kClosureEnvironment, kClosureHandler, kPureResult, kClosurePureResult, kDenseRollback,
  kLiteral, kNestedLiteral, kLiteralArguments, kLiteralReversed, kLiteralHandler,
  kLexical, kLexicalGuard, kLexicalWrite, kCellPostfix, kCellPostfixEarlyUse,
  kCellPostfixRepeatedUse, kCellPostfixCatchSnapshot
};
std::uint64_t Run(std::uint32_t count, abc::ProfileId profile, Corridor corridor = Corridor::kPure,
                  bool computed = false, bool global = false) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kCallee = 0, kArgument = 1, kSecondArgument = 2, kThis = 5, kParameter = 6;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kMOV_V8_V8), kArgument, kParameter,
      op(abc::Opcode::kLDA_V8), kParameter,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      op(abc::Opcode::kSTA_V8), kCallee};
  if (computed) {
    constexpr std::uint8_t kKey = 7;
    bytes = {op(abc::Opcode::kMOV_V8_V8), kArgument, kParameter,
        op(abc::Opcode::kLDAI_IMM32), kKey, 0, 0, 0,
        op(abc::Opcode::kLDOBJBYVALUE_IMM8_V8), 0, kParameter,
        op(abc::Opcode::kSTA_V8), kCallee};
  }
  if (global) {
    // The call argument is independent of the effectful receiver base. The
    // base has one source occurrence despite its second raw VM receiver use.
    bytes[2] = kThis;
    bytes.insert(bytes.begin() + 3, {op(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16), 0, 0, 0,
        op(abc::Opcode::kSTA_V8), kParameter});
  }
  const bool cell_postfix = corridor == Corridor::kCellPostfix || corridor == Corridor::kCellPostfixEarlyUse ||
      corridor == Corridor::kCellPostfixRepeatedUse || corridor == Corridor::kCellPostfixCatchSnapshot;
  const bool lexical = corridor == Corridor::kLexical || corridor == Corridor::kLexicalGuard ||
      corridor == Corridor::kLexicalWrite || cell_postfix;
  std::uint32_t try_begin = 0;
  if (lexical) {
    const std::vector<std::uint8_t> prelude{op(abc::Opcode::kNEWLEXENV_IMM8), 1,
        op(abc::Opcode::kLDA_V8), kParameter, op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0};
    try_begin = static_cast<std::uint32_t>(prelude.size());
    bytes.insert(bytes.begin(), prelude.begin(), prelude.end());
    if (corridor == Corridor::kCellPostfixCatchSnapshot) {
      const std::vector<std::uint8_t> save{op(abc::Opcode::kMOV_V8_V8), kSecondArgument, kParameter};
      bytes.insert(bytes.begin() + try_begin, save.begin(), save.end());
      try_begin += save.size();
    }
  }
  for (std::uint32_t i = 0; i < count; ++i)
    bytes.insert(bytes.end(), {op(abc::Opcode::kMOV_V8_V8), kArgument, kArgument});
  switch (corridor) {
    case Corridor::kCellPostfix: case Corridor::kCellPostfixEarlyUse:
    case Corridor::kCellPostfixRepeatedUse: case Corridor::kCellPostfixCatchSnapshot:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDLEXVAR_IMM4_IMM4), 0,
          op(abc::Opcode::kTONUMERIC_IMM8), 0, op(abc::Opcode::kSTA_V8), kArgument});
      if (corridor == Corridor::kCellPostfixCatchSnapshot) {
        // Both throws use the same handler, but the normal continuation of
        // ToNumeric changes the register that the handler reads.
        bytes.insert(bytes.end(), {op(abc::Opcode::kLDFALSE), op(abc::Opcode::kSTA_V8), kSecondArgument,
            op(abc::Opcode::kLDA_V8), kArgument});
      }
      bytes.insert(bytes.end(), {op(abc::Opcode::kINC_IMM8), 0});
      if (corridor == Corridor::kCellPostfixEarlyUse) {
        // Observe the already converted old value while the lexical cell
        // still contains the original object, before the write-back.
        bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kSecondArgument,
            op(abc::Opcode::kLDA_V8), kCallee,
            op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, kParameter, kArgument,
            op(abc::Opcode::kSTA_V8), kCallee,
            op(abc::Opcode::kLDA_V8), kSecondArgument});
      }
      bytes.insert(bytes.end(), {op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
      break;
    case Corridor::kLexical: case Corridor::kLexicalGuard: case Corridor::kLexicalWrite:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDLEXVAR_IMM4_IMM4), 0});
      if (corridor == Corridor::kLexicalGuard) {
        constexpr auto kGuard = static_cast<std::uint16_t>(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
        constexpr unsigned kByteBits = 8;
        bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kGuard),
            static_cast<std::uint8_t>(kGuard >> kByteBits), 0, 0});
      }
      bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument});
      if (corridor == Corridor::kLexicalWrite)
        bytes.insert(bytes.end(), {op(abc::Opcode::kLDTRUE), op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
      break;
    case Corridor::kLiteral: case Corridor::kNestedLiteral: case Corridor::kLiteralArguments:
    case Corridor::kLiteralReversed: case Corridor::kLiteralHandler: {
      const auto create = [&](std::uint8_t object) {
        bytes.insert(bytes.end(), {op(abc::Opcode::kCREATEEMPTYOBJECT), op(abc::Opcode::kSTA_V8), object});
      };
      const auto field = [&](std::uint8_t object) {
        bytes.insert(bytes.end(), {op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8), 0, 1, 0, object});
      };
      create(kArgument);
      if (corridor == Corridor::kNestedLiteral) create(kSecondArgument);
      for (std::uint32_t i = 0; i < count; ++i) {
        bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kParameter,
            op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 1, 0});
        field(corridor == Corridor::kNestedLiteral ? kSecondArgument : kArgument);
      }
      if (corridor == Corridor::kNestedLiteral) {
        bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSecondArgument}); field(kArgument);
      }
      if (corridor == Corridor::kLiteralArguments || corridor == Corridor::kLiteralReversed) {
        create(kSecondArgument);
        bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kParameter,
            op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 1, 0}); field(kSecondArgument);
      }
      break;
    }
    case Corridor::kClosure: case Corridor::kClosureEnvironment: case Corridor::kClosureHandler:
    case Corridor::kClosurePureResult:
      bytes.insert(bytes.end(), {op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0,
          op(abc::Opcode::kSTA_V8), kArgument});
      if (corridor == Corridor::kClosureEnvironment)
        bytes.insert(bytes.end(), {op(abc::Opcode::kNEWLEXENV_IMM8), 1, op(abc::Opcode::kPOPLEXENV)});
      break;
    case Corridor::kEffect:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kParameter,
          op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0}); break;
    case Corridor::kJump:
      bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2}); break;
    case Corridor::kBranch:
      bytes.insert(bytes.end(), {op(abc::Opcode::kJEQZ_IMM8), 2}); break;
    case Corridor::kChangedCatch:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDTRUE), op(abc::Opcode::kSTA_V8), kArgument}); break;
    case Corridor::kDuplicate:
      // Two effective callee uses must never duplicate a getter.
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee,
          op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, kParameter, kArgument}); break;
    case Corridor::kArgument: case Corridor::kArguments: case Corridor::kReversedArguments:
    case Corridor::kTypeofArgument:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kParameter,
          op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
      if (corridor == Corridor::kTypeofArgument)
        for (std::uint32_t i = 0; i < count; ++i)
          bytes.insert(bytes.end(), {op(abc::Opcode::kTYPEOF_IMM8), 0});
      bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument});
      if (corridor == Corridor::kArguments || corridor == Corridor::kReversedArguments)
        bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kParameter,
            op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kSTA_V8), kSecondArgument});
      break;
    case Corridor::kPure: case Corridor::kStableCatch: case Corridor::kWrongReceiver:
    case Corridor::kHandlerChange: case Corridor::kPureResult: case Corridor::kDenseRollback: break;
  }
  const auto before_call = static_cast<std::uint32_t>(bytes.size());
  if (corridor == Corridor::kCellPostfixEarlyUse) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee, op(abc::Opcode::kRETURN)});
  } else if (corridor == Corridor::kArguments || corridor == Corridor::kReversedArguments ||
      corridor == Corridor::kLiteralArguments || corridor == Corridor::kLiteralReversed ||
      corridor == Corridor::kCellPostfixRepeatedUse) {
    const bool reversed = corridor == Corridor::kReversedArguments || corridor == Corridor::kLiteralReversed;
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee,
        op(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, kParameter,
        reversed ? kSecondArgument : kArgument,
        reversed || corridor == Corridor::kCellPostfixRepeatedUse ? kArgument : kSecondArgument,
        op(abc::Opcode::kRETURN)});
  } else bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee,
      op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0,
      corridor == Corridor::kWrongReceiver ? kThis : kParameter, kArgument, op(abc::Opcode::kRETURN)});
  const bool pure_result = corridor == Corridor::kPureResult || corridor == Corridor::kClosurePureResult ||
      corridor == Corridor::kDenseRollback;
  if (pure_result) {
    test::Check(bytes.back() == op(abc::Opcode::kRETURN)); bytes.pop_back();
    for (std::uint32_t i = 0; i < count; ++i)
      bytes.insert(bytes.end(), {op(abc::Opcode::kTYPEOF_IMM8), 0});
    bytes.push_back(op(abc::Opcode::kRETURN));
  }
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  const bool snapshot = corridor == Corridor::kChangedCatch || corridor == Corridor::kStableCatch ||
      corridor == Corridor::kCellPostfixCatchSnapshot;
  if (snapshot) bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8),
      corridor == Corridor::kCellPostfixCatchSnapshot ? kSecondArgument : kArgument});
  bytes.push_back(op(abc::Opcode::kRETURN));
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {try_begin}; region.length = handler_pc - try_begin; region.handler_count = 1;
  if (corridor == Corridor::kHandlerChange || corridor == Corridor::kClosureHandler || corridor == Corridor::kLiteralHandler)
    region.length = before_call;
  abc::CatchHandler handler; handler.offset = {handler_pc}; handler.length = snapshot ? 3 : 1;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 4, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));
  IdfQuota ssa_work{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, ssa_work));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  std::vector<ExceptionLoadFact> loads;
  if (lexical) loads = std::get<ExceptionLocals>(ProveExceptionLocals(flow, env)).loads;
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries,
      value_work, {}, PendingExceptionValues::kLanguage, loads, {},
      cell_postfix ? CallResultValues::kLanguage : CallResultValues::kUnknown, FrameReceiver::kUnknown,
      cell_postfix ? kSourceArithmetic : ArithmeticSemantics::kPinnedRuntime));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  std::optional<OpId> property;
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation) ||
        std::holds_alternative<ValuePropertyRead>(graph.ops[i].operation)) {
      property = OpId{static_cast<std::uint32_t>(i)}; break;
    }
  test::Check(property.has_value());
  const auto kProperty = *property;
  std::vector<FunctionBinding> functions;
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueFunctionCreation>(graph.ops[i].operation))
      functions.push_back({OpId{static_cast<std::uint32_t>(i)}, FunctionOwnerId{1}, {}});
  const auto evaluation = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kReject, functions));
  if (corridor == Corridor::kDenseRollback) {
    auto candidate = evaluation;
    std::uint32_t writes = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto* unary = std::get_if<ValueUnary>(&graph.ops[i].operation);
      if (!unary || unary->op != UnaryOperator::kTypeOf || candidate.operations[i].kind != EvaluationKind::kInline) continue;
      candidate.operations[i] = {EvaluationKind::kRoot, {}, TemporaryReason::kCrossRegionValue};
      ++writes;
    }
    test::Check(writes >= count - 1);
    const auto source = candidate;
    TreeCheckBudget key_budget({});
    const ClassKeyOperands class_keys(graph, source, key_budget);
    const auto cost = std::get<PhaseEvaluationCost>(BuildPhaseExpressions(graph, candidate, {}, class_keys));
    test::Check(candidate.operations == evaluation.operations);
    auto exact = source;
    test::Check(std::holds_alternative<PhaseEvaluationCost>(
        BuildPhaseExpressions(graph, exact, {cost.bytes, cost.work}, class_keys)));
    auto refused = source;
    test::Check(std::get<EvaluationFailure>(
        BuildPhaseExpressions(graph, refused, {cost.bytes - 1, cost.work}, class_keys)) ==
        EvaluationError::kResourceLimit);
    std::cout << writes << " rollback writes, " << cost.bytes << " bytes, " << cost.work << " work\n";
    return cost.work;
  }
  const bool accepted = (lexical && !cell_postfix && corridor != Corridor::kLexicalWrite) ||
      corridor == Corridor::kCellPostfix || corridor == Corridor::kPure || corridor == Corridor::kEffect ||
      corridor == Corridor::kJump || corridor == Corridor::kStableCatch || (corridor == Corridor::kChangedCatch && !global) ||
      corridor == Corridor::kArgument || corridor == Corridor::kArguments || corridor == Corridor::kTypeofArgument ||
      corridor == Corridor::kClosure || pure_result || corridor == Corridor::kLiteral ||
      corridor == Corridor::kNestedLiteral || corridor == Corridor::kLiteralArguments;
  const bool fused = accepted || corridor == Corridor::kWrongReceiver;
  if (!cell_postfix || accepted)
    test::Check((evaluation.operations[kProperty.value].kind == EvaluationKind::kInline) == fused);
  if (corridor == Corridor::kEffect) {
    const auto& prefixes = evaluation.argument_prefixes;
    test::Check(prefixes.roots.size() == 1);
    const auto read = prefixes.roots.front();
    test::Check(read != kProperty && std::holds_alternative<ValueNamedRead>(graph.ops[read.value].operation));
    const auto use = prefixes.owners[read.value];
    test::Check(use && graph.uses[use->value].role == OperandRole::kArgument);
    const auto call = std::get<OpId>(graph.uses[use->value].owner);
    test::Check(evaluation.operations[kProperty.value].consumer == graph.ops[call.value].first_use);
  }
  for (const auto& function : functions)
    test::Check((evaluation.operations[function.creation.value].kind == EvaluationKind::kInline) == accepted);
  test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(graph, input)));
  const auto calls = BuildPhasedCallPlan(graph, evaluation);
  if (!cell_postfix || accepted) test::Check(std::holds_alternative<CallPlan>(calls) == accepted);
  if (cell_postfix) {
    std::optional<CellPostfix> native;
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      if (const auto cell = AbsorbedCellPostfix(graph, evaluation, OpId{i})) {
        test::Check(!native);
        native = cell;
      }
    }
    test::Check(native.has_value() == accepted);
    if (native) {
      auto extra = evaluation;
      extra.operations[kProperty.value] = {EvaluationKind::kCellUpdate, {}, {}};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, extra)));
      auto missing = evaluation;
      missing.operations[native->store.value] = {EvaluationKind::kRoot, {}, {}};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, missing)));
      auto wrong = evaluation;
      wrong.operations[native->update.value].consumer = graph.ops[native->conversion.value].first_use;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, wrong)));
      auto root = evaluation;
      root.operations[native->conversion.value] = {EvaluationKind::kRoot, {}, {}};
      root.phase_compositions = {native->conversion};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhaseExpressions(graph, root, {})));

      // Replay cannot move constituent exceptions to a different handler.
      // Corrupt just its dispatch certificate after import to exercise the
      // expression verifier without relying on the input decoder to refuse.
      auto different_catch = graph;
      const auto exit = [&](OpId operation) {
        return std::find_if(different_catch.exceptional_exits.begin(), different_catch.exceptional_exits.end(),
            [&](const auto& event) { return event.op == operation; });
      };
      const auto conversion = exit(native->conversion);
      const auto update = exit(native->update);
      test::Check(conversion != different_catch.exceptional_exits.end() &&
          update != different_catch.exceptional_exits.end());
      test::Check(conversion->handler && conversion->handler == update->handler);
      update->handler.reset();
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhaseExpressions(different_catch, evaluation, {})));
    }
  }
  if (corridor == Corridor::kWrongReceiver)
    test::Check(std::get<CallPlanFailure>(calls) == CallPlanError::kReceiver);
  const auto checked = std::get<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(
      graph, evaluation, {SemanticBudget{}.bytes, checked})));
  test::Check(std::get<EvaluationFailure>(VerifyPhasedEvaluationPlan(
      graph, evaluation, {SemanticBudget{}.bytes, checked - 1})) == EvaluationError::kWorkLimit);
  test::Check(std::holds_alternative<EvaluationPlan>(BuildPhasedEvaluationPlan(
      graph, {SemanticBudget{}.bytes, evaluation.work}, IncomingCells::kReject, functions)));
  // A rejected compound candidate can reach a different existing fallback
  // under a smaller construction budget. Replay of one sealed plan has the
  // exact cutoff asserted above.
  if (!cell_postfix || accepted) {
    const auto shorter = BuildPhasedEvaluationPlan(
        graph, {SemanticBudget{}.bytes, evaluation.work - 1}, IncomingCells::kReject, functions);
    if (const auto* fallback = std::get_if<EvaluationPlan>(&shorter)) {
      test::Check(!fused && fallback->work < evaluation.work);
      test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, *fallback)));
      const auto rejected = BuildPhasedCallPlan(graph, *fallback);
      test::Check(std::holds_alternative<CallPlanFailure>(rejected) &&
          std::get<CallPlanFailure>(rejected) == std::get<CallPlanFailure>(calls).kind);
    } else {
      test::Check(std::get<EvaluationFailure>(shorter) == EvaluationError::kWorkLimit);
    }
  }
  test::Check(std::get<EvaluationFailure>(VerifyPhaseExpressions(graph, evaluation, {0})) == EvaluationError::kResourceLimit);
  if (cell_postfix) return evaluation.work + std::get<PhaseEvaluationCost>(VerifyPhaseExpressions(graph, evaluation, {})).work;
  if (!fused) {
    auto immediate = evaluation;
    immediate.operations[kProperty.value] = {EvaluationKind::kElidedPure, {}, {}, LogicalObservations::kOrdinary, true};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, immediate)));
    auto forged = evaluation;
    const auto call = snapshot ? graph.ops.size() - 4 : graph.ops.size() - 3;
    forged.operations[kProperty.value] = {EvaluationKind::kInline, graph.ops[call].first_use, {}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    for (const auto& function : functions) {
      forged = evaluation;
      forged.operations[function.creation.value] = {EvaluationKind::kInline,
          UseId{graph.ops[call].first_use.value + 2}, {}}; // callee, receiver, callback.
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    }
  } else {
    auto malformed = graph;
    const auto consumer = *evaluation.operations[kProperty.value].consumer;
    const auto call = std::get<OpId>(graph.uses[consumer.value].owner);
    if (corridor == Corridor::kChangedCatch) {
      test::Check(evaluation.exception_stage_domain == ExceptionStageDomain::kUniform);
      auto local_staging = evaluation;
      local_staging.exception_stage_domain = ExceptionStageDomain::kOriginal;
      test::Check(std::holds_alternative<EvaluationFailure>(
          VerifyPhasedEvaluationPlan(graph, local_staging)));
    }
    if (pure_result) {
      // The call retains its original exceptional execution site. Only its
      // legal getter/callback subtree fuses; the pure result is still separate.
      test::Check(evaluation.operations[call.value].kind == EvaluationKind::kRoot);
      const auto& wrapper = graph.ops[call.value + 1];
      test::Check(std::holds_alternative<ValueUnary>(wrapper.operation));
      auto forged = evaluation;
      forged.operations[call.value] = {EvaluationKind::kInline, wrapper.first_use, {}};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    }
    malformed.ops[call.value].use_count = 0;
    // Sealed compositions check ownership before the ordinary operand walk.
    const auto expected = (corridor == Corridor::kJump || corridor == Corridor::kChangedCatch)
        ? EvaluationError::kOwnership : EvaluationError::kInvalidGraph;
    test::Check(std::get<EvaluationFailure>(VerifyPhaseExpressions(malformed, evaluation, {})) == expected);
    auto forged = evaluation;
    forged.operations[kProperty.value].consumer = graph.ops[kProperty.value].first_use;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    forged = evaluation;
    forged.operations[kProperty.value].consumer = UseId{static_cast<std::uint32_t>(graph.uses.size())};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
  }
  // Include the planner's bounded retry, not just independent verification.
  return evaluation.work + std::get<PhaseEvaluationCost>(VerifyPhaseExpressions(graph, evaluation, {})).work;
}

enum class SnapshotPath { kDirect, kInnerHandler };
std::uint64_t CatchSnapshots(abc::ProfileId profile, std::uint32_t count, bool changed,
                            bool split, SnapshotPath path = SnapshotPath::kDirect) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kCurrent = 0, kSaved = 1, kCallee = 2, kArgument = 3;
  constexpr std::uint8_t kFlag = 7, kFirst = 8, kSecond = 9, kPrior = 10, kOther = 11, kTarget = 12;
  std::vector<std::uint8_t> bytes{
      op(abc::Opcode::kLDA_V8), kFlag, op(abc::Opcode::kJEQZ_IMM8), 10,
      op(abc::Opcode::kMOV_V8_V8), kCurrent, kFirst, op(abc::Opcode::kMOV_V8_V8), kSaved, kPrior,
      op(abc::Opcode::kJMP_IMM8), 8,
      op(abc::Opcode::kMOV_V8_V8), kCurrent, kSecond, op(abc::Opcode::kMOV_V8_V8), kSaved, kOther};
  const auto read = [&](std::uint8_t name) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kTarget,
        op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, name, 0});
  };
  const auto save = [&](std::uint8_t source) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kMOV_V8_V8), kSaved, source});
  };
  const auto begin = static_cast<std::uint32_t>(bytes.size());
  read(0); // A throw here observes the first phi before either snapshot.
  const auto first = static_cast<std::uint32_t>(bytes.size());
  save(kCurrent);
  for (std::uint32_t i = 0; i < count; ++i) {
    read(1);
    save(kCurrent);
  }
  // Every inner throw carries the same ordinary join. A throw before
  // entering this try still needs the outer handler's original slot.
  if (path == SnapshotPath::kInnerHandler) {
    read(1);
    bytes.push_back(op(abc::Opcode::kRETURN));
  }
  const auto caught = static_cast<std::uint32_t>(bytes.size());
  if (split) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
  read(2);
  bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kCallee});
  const auto last = static_cast<std::uint32_t>(bytes.size());
  save(changed ? kSecond : kCurrent);
  read(3);
  bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kArgument, op(abc::Opcode::kLDA_V8), kCallee,
      op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, kTarget, kArgument, op(abc::Opcode::kRETURN)});
  const auto end = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kRETURN)});
  auto body = test::Body(bytes);
  if (path == SnapshotPath::kInnerHandler) {
    abc::TryRegion inner;
    inner.offset = {first}; inner.length = caught - first; inner.handler_count = 1;
    abc::CatchHandler nested;
    nested.offset = {caught}; nested.length = end - caught;
    body.tries.push_back(inner); body.handlers.push_back(nested);
  }
  abc::TryRegion region;
  region.offset = {begin}; region.length = end - begin; region.handler_count = 1;
  region.first_handler = static_cast<std::uint32_t>(body.handlers.size());
  abc::CatchHandler handler;
  handler.offset = {end}; handler.length = 3;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 9, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));
  IdfQuota ssa_work{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, ssa_work));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries,
      value_work, {}, PendingExceptionValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto result_at = [&](std::uint32_t pc) {
    for (const auto& item : graph.ops)
      if (graph.origins[item.origin.value].pc.value == pc) return *item.result;
    std::abort();
  };
  const auto initial = result_at(first);
  const auto final = result_at(last);
  if (path == SnapshotPath::kDirect) {
    // A proved common value can use the original schedule. The later-copy
    // forgery below still requires the verifier to reject a missing write.
    if (!changed) test::Check(evaluation.exception_stage_domain == ExceptionStageDomain::kOriginal);
    test::Check((evaluation.aliases[initial.value] == evaluation.aliases[final.value]) == !changed);
  }
  test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, evaluation)) == !changed);
  const auto work = std::get<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation));
  if (path == SnapshotPath::kInnerHandler) {
    if (!changed) {
      test::Check(evaluation.phis->catch_bindings == CatchPhiBindings::kEquivalent);
      test::Check(evaluation.exceptions->slots.size() == 1);
    }
    return work + evaluation.work;
  }
  auto forged = evaluation;
  if (changed) {
    forged.aliases[final.value] = evaluation.aliases[initial.value];
  } else {
    // These copies have equal inputs, but keeping the later assignment
    // cannot serve the handler when the first property access throws.
    for (auto& root : forged.aliases)
      if (root == initial) root = final;
    forged.operations[std::get<OpResult>(graph.values[initial.value].origin).op.value].kind = EvaluationKind::kAlias;
    forged.operations[std::get<OpResult>(graph.values[final.value].origin).op.value].kind = EvaluationKind::kRoot;
  }
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationAliases(graph, forged, {})));
  return work + evaluation.work;
}

// The nested protected body keeps a caught slot alive on both arms of a
// Reference argument. The handler can read it across a call that throws,
// even when there are no repeated Before snapshots to coalesce.
void CatchBindingThroughSelection(abc::ProfileId profile, bool changed, bool compact_copy) {
  const auto opcode = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kCurrent = 0, kSaved = 1, kCallee = 2, kArgument = 3;
  constexpr std::uint8_t kFirst = 7, kSecond = 8, kOther = 9, kTarget = 10;
  std::vector<std::uint8_t> bytes;
  const auto point = [&] { return static_cast<std::uint32_t>(bytes.size()); };
  const auto copy = [&](std::uint8_t dest, std::uint8_t src) {
    if (compact_copy) {
      constexpr unsigned kRegisterBits = 4;
      const auto operands = static_cast<std::uint8_t>((src << kRegisterBits) | dest);
      bytes.insert(bytes.end(), {opcode(abc::Opcode::kMOV_V4_V4), operands});
    } else bytes.insert(bytes.end(), {opcode(abc::Opcode::kMOV_V8_V8), dest, src});
  };
  const auto load = [&](std::uint8_t reg) {
    bytes.insert(bytes.end(), {opcode(abc::Opcode::kLDA_V8), reg});
  };
  const auto read = [&](std::uint8_t name) {
    load(kTarget);
    bytes.insert(bytes.end(), {opcode(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, name, 0});
  };
  const auto jump = [&](abc::Opcode code) {
    const auto at = point();
    bytes.insert(bytes.end(), {opcode(code), 0});
    return at;
  };
  const auto target = [&](std::uint32_t at) {
    test::Check(point() > at && point() - at <= INT8_MAX);
    bytes[at + 1] = static_cast<std::uint8_t>(point() - at);
  };
  copy(kSaved, kOther);
  const auto start = point();
  copy(kCurrent, kFirst);
  read(0);
  copy(kCurrent, kSecond);
  read(1);
  load(kCurrent);
  bytes.push_back(opcode(abc::Opcode::kRETURN));
  const auto caught = point();
  copy(kSaved, kCurrent);
  read(2);
  bytes.insert(bytes.end(), {opcode(abc::Opcode::kSTA_V8), kCallee});
  read(3);
  bytes.insert(bytes.end(), {opcode(abc::Opcode::kSTA_V8), kArgument,
      opcode(abc::Opcode::kLDNULL), opcode(abc::Opcode::kSTRICTEQ_IMM8_V8), 0, kArgument});
  const auto nullish = jump(abc::Opcode::kJNEZ_IMM8);
  bytes.insert(bytes.end(), {opcode(abc::Opcode::kLDUNDEFINED),
      opcode(abc::Opcode::kSTRICTEQ_IMM8_V8), 0, kArgument});
  copy(kSaved, kCurrent);
  const auto defined = jump(abc::Opcode::kJEQZ_IMM8);
  target(nullish);
  copy(kSaved, changed ? kOther : kCurrent);
  bytes.insert(bytes.end(), {opcode(abc::Opcode::kLDTRUE), opcode(abc::Opcode::kSTA_V8), kArgument});
  target(defined);
  load(kCallee);
  bytes.insert(bytes.end(), {opcode(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, kTarget, kArgument,
      opcode(abc::Opcode::kRETURN)});
  const auto nested_caught = point();
  load(kSaved);
  bytes.push_back(opcode(abc::Opcode::kRETURN));

  auto body = test::Body(bytes);
  for (const auto end : {caught, nested_caught}) {
    abc::TryRegion region;
    region.offset = {start}; region.length = end - start; region.handler_count = 1;
    region.first_handler = static_cast<std::uint32_t>(body.handlers.size());
    abc::CatchHandler handler;
    handler.offset = {end}; handler.length = (end == caught ? nested_caught : point()) - end;
    body.tries.push_back(region); body.handlers.push_back(handler);
  }
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 7, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));
  IdfQuota ssa_work{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, ssa_work));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries,
      value_work, {}, PendingExceptionValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto calls = BuildPhasedCallPlan(graph, evaluation);
  const auto snapshots = std::get<CatchSnapshotAliases>(BuildCatchSnapshotAliases(graph, evaluation, {}));
  test::Check(snapshots.values.empty() && snapshots.has_catch_phi_candidate == !changed);
  test::Check(evaluation.phis && evaluation.phis->has_phi_binding_roots == !changed);
  test::Check(std::holds_alternative<CallPlan>(calls) == !changed);
  if (!changed) {
    test::Check(evaluation.phis->catch_bindings == CatchPhiBindings::kReuse);
    // Replay with its accounted work and memory allowance. The older plan
    // has enough work for its own decline, never for silently losing a proof.
    test::Check(std::holds_alternative<EvaluationPlan>(BuildPhasedEvaluationPlan(
        graph, {SemanticBudget{}.bytes, evaluation.work})));
  }
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view{argv[1]} == "--rollback-scale") {
    std::uint64_t previous = 0;
    for (const auto count : {200U, 201U, 400U, 800U}) {
      const auto work = Run(count, abc::ProfileId::kDynamic1206, Corridor::kDenseRollback);
      if (previous) test::Check(work < 3 * previous);
      previous = work;
    }
    return 0;
  }
  if (argc == 2 && std::string_view{argv[1]} == "--cell-postfix") {
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                              abc::ProfileId::kDynamic1301}) {
      for (const auto postfix : {Corridor::kCellPostfixEarlyUse, Corridor::kCellPostfixRepeatedUse,
          Corridor::kCellPostfixCatchSnapshot}) Run(1, profile, postfix);
      std::uint64_t previous = 0;
      for (const auto count : {1U, 2U, 200U, 201U, 402U}) {
        const auto work = Run(count, profile, Corridor::kCellPostfix);
        if (count == 201) test::Check(work < 2 * previous);
        if (count == 402) test::Check(work < 3 * previous);
        previous = work;
      }
    }
    return 0;
  }
  if (argc == 2 && std::string_view{argv[1]} == "--catch-snapshots") {
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                               abc::ProfileId::kDynamic1301}) {
      CatchSnapshots(profile, 1, false, false);
      CatchSnapshots(profile, 1, false, true);
      CatchSnapshots(profile, 1, true, false);
      for (const auto split : {false, true})
        for (const auto changed : {false, true})
          for (const auto count : {1U, 2U})
            CatchSnapshots(profile, count, changed, split, SnapshotPath::kInnerHandler);
      for (const auto compact_copy : {false, true}) {
        CatchBindingThroughSelection(profile, false, compact_copy);
        CatchBindingThroughSelection(profile, true, compact_copy);
      }
    }
    const auto work = CatchSnapshots(abc::ProfileId::kDynamic1206, 200, false, false);
    const auto adjacent = CatchSnapshots(abc::ProfileId::kDynamic1206, 201, false, true);
    const auto scaled = CatchSnapshots(abc::ProfileId::kDynamic1206, 400, false, false);
    test::Check(adjacent < work * 2 && scaled < adjacent * 3);
    return 0;
  }
  test::Check(argc == 1);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                            abc::ProfileId::kDynamic1301}) {
    Run(1, profile, Corridor::kLexical);
    Run(1, profile, Corridor::kLexicalGuard);
    Run(1, profile, Corridor::kLexicalWrite);
    std::uint64_t previous_lexical = 0;
    for (const auto count : {1U, 2U, 200U, 201U, 402U}) {
      const auto work = Run(count, profile, Corridor::kLexicalGuard);
      if (count == 402) test::Check(work < 3 * previous_lexical);
      previous_lexical = work;
    }
    std::uint32_t prior_count = 0;
    std::uint64_t prior_work = 0, prior_wrapped_work = 0, prior_retry_work = 0;
    constexpr std::uint32_t kScalingStart = 200;
    for (const auto count : {1U, kScalingStart, 201U, 402U, 1608U}) {
      const auto work = Run(count, profile);
      const auto wrapped_work = Run(count, profile, Corridor::kTypeofArgument);
      Run(count, profile, Corridor::kClosure);
      Run(count, profile, Corridor::kPureResult);
      const auto retry_work = Run(count, profile, Corridor::kClosurePureResult);
      if (prior_count >= kScalingStart) {
        test::Check(work <= prior_work * (count / prior_count + 1));
        test::Check(wrapped_work <= prior_wrapped_work * (count / prior_count + 1));
        test::Check(retry_work <= prior_retry_work * (count / prior_count + 1));
      }
      prior_count = count; prior_work = work; prior_wrapped_work = wrapped_work;
      prior_retry_work = retry_work;
    }
    Run(2, profile, Corridor::kPure, true);
    for (const auto count : {1U, 200U, 201U, 402U}) {
      Run(count, profile, Corridor::kPure, false, true);
      Run(count, profile, Corridor::kPure, true, true);
    }
    for (const auto corridor : {Corridor::kWrongReceiver, Corridor::kDuplicate, Corridor::kEffect,
        Corridor::kChangedCatch, Corridor::kStableCatch, Corridor::kHandlerChange})
      Run(2, profile, corridor, false, true);
    for (const auto corridor : {Corridor::kEffect, Corridor::kJump, Corridor::kBranch,
        Corridor::kChangedCatch, Corridor::kStableCatch, Corridor::kWrongReceiver, Corridor::kDuplicate,
        Corridor::kArgument, Corridor::kArguments, Corridor::kReversedArguments, Corridor::kHandlerChange,
        Corridor::kTypeofArgument, Corridor::kClosure, Corridor::kClosureEnvironment, Corridor::kClosureHandler,
        Corridor::kLiteral, Corridor::kNestedLiteral, Corridor::kLiteralArguments, Corridor::kLiteralReversed,
        Corridor::kLiteralHandler})
      Run(2, profile, corridor);
    for (const auto corridor : {Corridor::kLiteral, Corridor::kNestedLiteral, Corridor::kLiteralArguments}) {
      std::uint64_t previous = 0;
      for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
        const auto work = Run(count, profile, corridor);
        if (count > 201) test::Check(work < 3 * previous);
        previous = work;
      }
    }
  }
}
