// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/value_import.h"

#include "analysis/ssa_fixture.h"
#include "value_edits.h"
#include "../../../src/analysis/value_call.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
enum class Form { kOrdinary, kReceiver, kConstruct };
void Import(Form form, std::uint8_t arguments) {
  // v7 ISA: LDA, CALLRANGE/CALLTHISRANGE/NEWOBJRANGE, RETURNUNDEFINED.
  // Construction's encoded count includes its constructor occurrence.
  constexpr std::uint8_t kLoad = 0x60, kCall = 0x73, kReceiver = 0x31,
      kConstruct = 0x08, kReturnUndefined = 0x65;
  const auto opcode = form == Form::kOrdinary ? kCall :
      form == Form::kReceiver ? kReceiver : kConstruct;
  const std::uint8_t encoded = form == Form::kConstruct ? arguments + 1 : arguments;
  const std::uint8_t first = form == Form::kOrdinary ? 1 : 0;
  const auto body = test::Body({kLoad, 0, opcode, 0, encoded, first, kReturnUndefined});
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(0, static_cast<std::uint32_t>(arguments) + 3, {false, false, false, false}));
  auto method = std::get<SemanticMethod>(BuildSemanticMethod(
      body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, frame.registers, frame.locals));
  const auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!VerifyImportedValues(graph, method, proof, frame));
  const auto& call = graph.ops[1];
  if (form == Form::kConstruct) {
    test::Check(std::get<ValueConstruct>(call.operation).arguments == arguments);
  } else {
    const auto invoke = std::get<ValueInvoke>(call.operation);
    test::Check(invoke.arguments == arguments);
    test::Check(invoke.receiver == (form == Form::kReceiver ? InvokeReceiver::kExplicit : InvokeReceiver::kUndefined));
  }
  const auto prefix = form == Form::kReceiver ? 2U : 1U;
  test::Check(call.use_count == arguments + prefix);
  test::Check(graph.uses[call.first_use.value].role ==
      (form == Form::kConstruct ? OperandRole::kConstructor : OperandRole::kCallee));
  for (std::uint32_t i = prefix; i < call.use_count; ++i) {
    const auto& use = graph.uses[call.first_use.value + i];
    test::Check(use.role == OperandRole::kArgument && use.input->ordinal == i);
  }
  test::Check(call.result && !graph.values[call.result->value].first_use);
  test::Check(graph.exceptional_exits.size() == 1 && graph.exceptional_exits[0].op == OpId{1});
  auto erased_effects = call;
  erased_effects.normal = erased_effects.before_throw = LanguageEffect::kNone;
  erased_effects.exceptional = ExceptionalCompletion::kImpossible;
  test::Check(!CanErasePureOp(erased_effects));
  auto invalid = graph;
  test::Check(call.operand_provenance == OperandProvenance::kImported);
  const auto project = [&] {
    return form == Form::kConstruct ? ProjectValueCall<ValueConstruct>(invalid, {1})
                                    : ProjectValueCall<ValueInvoke>(invalid, {1});
  };
  const auto view = project();
  test::Check(view && MatchesRetainedReads(*view, 1) && !MatchesRetainedReads(*view, 0));
  invalid.ops[1].before_throw = LanguageEffect::kNone;
  test::Check(!project());
  invalid.ops[1] = call;
  invalid.ops[1].exceptional = ExceptionalCompletion::kImpossible;
  test::Check(!project());
  invalid.ops[1] = call;
  invalid.ops[1].exception_cause = ExceptionCause::kResourceExhaustion;
  test::Check(!project());
  invalid.ops[1] = call;
  invalid.ops[1].operand_provenance = OperandProvenance::kSynthetic;
  const auto lost = VerifyImportedValues(invalid, method, proof, frame);
  test::Check(lost && lost->kind == ValueImportError::kInputMismatch);
  // The export path must independently reject the conflicting owner,
  // even after the first read and the exception effects disappear.
  invalid.ops[1].before_throw = LanguageEffect::kNone;
  test::Check(!project());
  for (std::uint32_t n = 0; n < call.use_count; ++n)
    invalid.uses[call.first_use.value + n].input.reset();
  test::Check(!project());
  invalid = graph;
  for (auto disposition : {OriginDisposition::kElidedPure, OriginDisposition::kCombined,
                           OriginDisposition::kElidedResetTransport}) {
    invalid.origins[call.origin.value].disposition = disposition;
    test::Check(!project());
    test::Check(!MatchesCallOccurrence(invalid, invalid.uses[call.first_use.value], 0));
  }
  invalid = graph;
  for (std::uint32_t n = 0; n < call.use_count; ++n) {
    auto& use = invalid.uses[call.first_use.value + n];
    test::Check(MatchesCallOccurrence(invalid, use, n));
  }
  for (std::uint32_t n = 0; n < call.use_count; ++n)
    invalid.uses[call.first_use.value + n].input.reset();
  test::Check(!MatchesCallOccurrence(invalid, invalid.uses[call.first_use.value], 0));
  const auto erased = project();
  test::Check(erased && !erased->MatchReads(call.use_count, [](auto, const auto&) { return true; }));
  invalid = graph;
  invalid.input.sites[1] = OpId{0};
  test::Check(!project());
  invalid.input.sites.clear();
  const auto projected = project();
  test::Check(projected && MatchesRetainedReads(*projected, 1));
  invalid.uses[call.first_use.value].input.reset();
  test::Check(!MatchesCallOccurrence(invalid, invalid.uses[call.first_use.value], 0));
  invalid = graph;
  invalid.uses[call.first_use.value].role = OperandRole::kStoredValue;
  test::Check(VerifyImportedValues(invalid, method, proof, frame)->kind == ValueImportError::kOperandMismatch);
  invalid = graph;
  std::visit([](auto& operation) {
    using T = std::decay_t<decltype(operation)>;
    if constexpr (std::is_same_v<T, ValueInvoke> || std::is_same_v<T, ValueConstruct>) ++operation.arguments;
  }, invalid.ops[1].operation);
  test::Check(VerifyImportedValues(invalid, method, proof, frame)->kind == ValueImportError::kInputMismatch);
  auto& instruction = method.instructions[1];
  auto& effect = instruction.effects.normal_registers;
  if (form == Form::kOrdinary && !arguments) {
    std::get<OrdinaryCall>(instruction.operation).callee = abc::RegisterId{0};
    effect.reads[0] = abc::RegisterId{0};
  } else if (form == Form::kReceiver) {
    auto& receiver = std::get<ReceiverCall>(instruction.operation).receiver;
    ++receiver.value;
    effect.reads[1] = receiver;
  } else {
    // The call shape and all occurrence ordinals still match. A change
    // to both the typed range and its effects invalidates the old SSA.
    auto& range = form == Form::kConstruct
        ? std::get<ConstructorCall>(instruction.operation).inputs
        : std::get<CallRange>(std::get<OrdinaryCall>(instruction.operation).arguments);
    test::Check(effect.range && effect.range->first == range.first);
    ++range.first.value;
    effect.range->first = range.first;
  }
  const auto stale = VerifyImportedValues(graph, method, proof, frame);
  test::Check(stale && stale->kind == ValueImportError::kInputMismatch && stale->pc == instruction.pc);
}
}  // namespace
int main() {
  for (const auto form : {Form::kOrdinary, Form::kReceiver, Form::kConstruct})
    for (const auto count : {0, 1, 3, 200, 201}) Import(form, count);
}
