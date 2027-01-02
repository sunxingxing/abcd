// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "call_operands.h"
#include "operand_view.h"
#include "abcd/analysis/exception_edge.h"
#include "abcd/analysis/value_import.h"

#include <cstdlib>
#include <limits>

namespace {
using namespace abcd;
using namespace abcd::analysis;
void Check(bool condition) { if (!condition) std::abort(); }
constexpr auto invocation = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                            LanguageEffect::kUserCode;
void CheckInvocation(SemanticInstruction input, LanguageEffect flags) {
  auto& effects = input.effects;
  effects.normal = effects.before_throw = flags;
  effects.exceptional = ExceptionalCompletion::kMayThrow;
  Check(std::holds_alternative<OperandView>(OperandView::Build(input)));
  static_cast<void>(OperandView::ForImport(input));
  const auto valid = effects;
  const auto reject = [&] {
    // The physical reads and write are unchanged.
    Check(std::holds_alternative<CallOperands>(CallOperands::Build(input)));
    Check(std::get<OperandViewError>(OperandView::Build(input)) == OperandViewError::kMismatch);
    try {
      static_cast<void>(OperandView::ForImport(input));
      Check(false);
    } catch (const ValueImportFailure& failure) {
      Check(failure.kind == ValueImportError::kOperandMismatch && failure.pc == input.pc);
    }
    effects = valid;
  };
  effects.before_throw = LanguageEffect::kNone;
  reject();
  effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite;
  reject();
  effects.exceptional = ExceptionalCompletion::kImpossible;
  reject();
  effects.exceptional = ExceptionalCompletion::kAlwaysThrow;
  reject();
  effects.exception_cause = ExceptionCause::kResourceExhaustion;
  reject();
  effects.exception_refinement = ExceptionRefinement::kInertNumeric;
  reject();
  if (flags != invocation) {
    effects.normal = effects.before_throw = invocation;
    reject();
  }
  if (flags == (invocation | LanguageEffect::kAllocation | LanguageEffect::kArgumentsRead)) {
    effects.normal = effects.before_throw = invocation | LanguageEffect::kAllocation;
    reject();
  }
}

void InvocationForms() {
  // Match the physical read list exactly, including repeated registers.
  // Only the invocation form can distinguish an array from a list here.
  for (unsigned n : {0u, 1u, 2u}) {
    CallRegisters args{{abc::RegisterId{7}, abc::RegisterId{7}}, static_cast<std::uint8_t>(n)};
    SemanticInstruction instruction{{0}, ReceiverCall{{7}, args, CallArgumentForm::kApplyArray}, {}};
    auto& effects = instruction.effects.normal_registers;
    effects.read_count = static_cast<std::uint8_t>(2 + n);
    effects.reads = {Accumulator{}, abc::RegisterId{7}, abc::RegisterId{7}, abc::RegisterId{7}};
    effects.write = Accumulator{};
    Check(std::holds_alternative<CallOperands>(CallOperands::Build(instruction)) == (n == 1));
    if (n == 1) CheckInvocation(instruction, invocation | LanguageEffect::kAllocation);
    auto& form = std::get<ReceiverCall>(instruction.operation).form;
    form = static_cast<CallArgumentForm>(255);
    Check(std::get<OperandViewError>(OperandView::Build(instruction)) == OperandViewError::kMismatch);
    form = CallArgumentForm::kRegisters;
    Check(std::holds_alternative<CallOperands>(CallOperands::Build(instruction)));
  }
  SemanticInstruction ordinary{{0}, OrdinaryCall{CallRegisters{}}, {}};
  auto& reads = ordinary.effects.normal_registers;
  reads.read_count = 1;
  reads.reads[0] = Accumulator{};
  reads.write = Accumulator{};
  CheckInvocation(ordinary, invocation);
  auto& call = std::get<OrdinaryCall>(ordinary.operation);
  call.range_semantics = RangeCallSemantics::kIsaLayout;
  Check(std::get<CallOperandError>(CallOperands::Build(ordinary)) == CallOperandError::kSlot);
  call.arguments = CallRange{{0}, 0};
  Check(std::holds_alternative<CallOperands>(CallOperands::Build(ordinary)));
  call.range_semantics = static_cast<RangeCallSemantics>(255);
  Check(std::get<CallOperandError>(CallOperands::Build(ordinary)) == CallOperandError::kSlot);
}

void FixedCalls() {
  CallRegisters arguments{{abc::RegisterId{7}, abc::RegisterId{7}}, 2};
  SemanticInstruction instruction{{0}, ReceiverCall{{7}, arguments}, {}};
  auto& effects = instruction.effects.normal_registers;
  effects.read_count = 4;
  effects.reads = {Accumulator{}, abc::RegisterId{7}, abc::RegisterId{7}, abc::RegisterId{7}};
  effects.write = Accumulator{};
  const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
  CheckInvocation(instruction, invocation);
  Check(plan.Count() == 4);
  instruction.pc = abc::CodeOffset{16};
  instruction.origin = abc::CodeOffset{8};
  instruction.effects.exceptional = ExceptionalCompletion::kMayThrow;
  const auto view = plan.View(instruction);
  Check(view.Unresolved().ReadsTarget() && !view.Unresolved().ExactTransfer());
  Check(view.Unresolved().linkage == ir::TargetOwner::kUnknown);
  Check(view.Unresolved().indirection == ir::CallIndirection::kNone);
  Check(view.Unresolved().implementation == ir::Implementation::kUnknown &&
        !view.Unresolved().ExactLocalEntry());
  Check(view.site.position == 16 && view.MatchesTransfer(8, ir::TargetSource::kIndirect, false));
  Check(!view.MatchesTransfer(16, ir::TargetSource::kIndirect, false));
  Check(view.HasLocalContinuation() && view.effects.abrupt == ir::Completion::kMayThrow);
  Check(view.NormalControl() == ir::NormalPath::kFallthrough);
  Check(view.PossibleRoute(ir::CallOutcome::kThrow) == ir::CallRoute::kUnwind);
  Check(!view.PossibleRoute(ir::CallOutcome::kFault));
  using G = ir::CallGuarantee;
  auto closed = view;
  closed.completion.Establish(G::kNoNormalReturn);
  Check(!closed.HasLocalContinuation() && !closed.PossibleRoute(ir::CallOutcome::kNormal));
  Check(closed.MatchesTransfer(8, ir::TargetSource::kIndirect, false));
  Check(!closed.MatchesReturningTransfer(8, ir::TargetSource::kIndirect, false));
  Check(closed.PossibleRoute(ir::CallOutcome::kThrow) == ir::CallRoute::kUnwind);
  Check(!closed.PossibleRoute(ir::CallOutcome::kFault));
  Check(view.HasLocalContinuation());
  closed.completion.Revoke(G::kNoNormalReturn);
  Check(closed.HasLocalContinuation());
  Check(closed.MatchesReturningTransfer(8, ir::TargetSource::kIndirect, false));
  closed.completion.Establish(G::kNoThrow);
  Check(!closed.PossibleRoute(ir::CallOutcome::kThrow));
  Check(!closed.PossibleRoute(ir::CallOutcome::kFault));
  Check(closed.PossibleRoute(ir::CallOutcome::kNoReturn) == ir::CallRoute::kStop);
  Check(closed.HasLocalContinuation());
  closed.completion.Revoke(G::kNoThrow);
  Check(closed.PossibleRoute(ir::CallOutcome::kThrow) == ir::CallRoute::kUnwind);
  const auto may = ir::CallContract::FromCompletion(view.effects.abrupt);
  Check(may.Proves(G::kNoFault) && !may.Proves(G::kNoThrow) && !may.Proves(G::kTerminates));
  ExceptionDispatch dispatch;
  dispatch.spans.push_back({{16}, {18}, {{0}, {0}, {24}}});
  const auto caught = ResolveExceptionEdge(instruction, dispatch);
  Check(caught && caught->target && caught->target->handler_pc.value == 24);
  Check(std::holds_alternative<PendingException>(caught->exception));
  instruction.effects.exceptional = ExceptionalCompletion::kAlwaysThrow;
  Check(!closed.completion.MayReturnNormally(plan.View(instruction).effects.abrupt));
  Check(!plan.View(instruction).HasLocalContinuation());
  Check(!plan.View(instruction).PossibleRoute(ir::CallOutcome::kNormal));
  Check(plan.View(instruction).NormalControl() == ir::NormalPath::kTerminal);
  instruction.effects.normal = LanguageEffect::kHeapRead;
  instruction.effects.before_throw = LanguageEffect::kModuleWrite;
  ir::EffectFootprint thrown;
  thrown.Include(plan.View(instruction).effects);
  Check(thrown.language_throw && !thrown.machine_fault && !thrown.reads && thrown.writes &&
        !thrown.interrupted_read && thrown.interrupted_write);
  const auto propagated = ResolveExceptionEdge(instruction, {});
  Check(propagated && !propagated->target);
  instruction.effects.exceptional = ExceptionalCompletion::kImpossible;
  ir::EffectFootprint normal;
  normal.Include(plan.View(instruction).effects);
  Check(!normal.language_throw && !normal.machine_fault && normal.reads && !normal.writes &&
        !normal.interrupted_read && !normal.interrupted_write);
  thrown.Include(plan.View(instruction).effects);
  Check(thrown.reads && thrown.writes && thrown.language_throw && !thrown.interrupted_read);
  Check(!thrown.Saturated());
  auto complete = thrown;
  complete.interrupted_read = true;
  Check(!complete.Saturated());  // A language throw does not imply a machine fault.
  complete.machine_fault = true;
  Check(complete.Saturated());
  complete.interrupted_write = false;
  Check(!complete.Saturated());
  Check(!ResolveExceptionEdge(instruction, dispatch));
  Check(plan.View(instruction).HasLocalContinuation());
  Check(!ir::CallContract::FromCompletion(plan.View(instruction).effects.abrupt)
             .Proves(G::kTerminates));
  Check(!ir::CallContract::FromCompletion(ir::Completion::kImpossible)
             .Proves(ir::CallGuarantee::kNoMemoryWrite));
  instruction.effects.exceptional = ExceptionalCompletion::kMayThrow;
  Check(&view.inputs == &plan);
  Check(view.MatchReads(4, [](auto ordinal, const auto& read) { return ordinal == read.read_ordinal; }));
  Check(!view.MatchReads(3, [](auto, const auto&) { return true; }));
  Check(!view.MatchReads(4, [](auto ordinal, const auto&) { return ordinal != 2; }));
  // A range on the observer side cannot hide a fixed repeated argument.
  Check(!view.MatchWithUnitStrideSuffix(4, 3, [](auto i, const auto&) { return i != 3; }));
  auto stale = view;
  stale.source = ir::TargetSource::kImplicit;
  Check(!stale.MatchReads(4, [](auto, const auto&) { return true; }));
  Check(!view.MatchWithUnitStrideSuffix(4, UINT32_MAX, [](auto, const auto&) { return true; }));
  Check(plan.At(0)->role == OperandRole::kCallee);
  Check(plan.At(1)->role == OperandRole::kReceiver);
  for (std::uint32_t i = 2; i < 4; ++i) {
    Check(plan.At(i)->role == OperandRole::kArgument);
    Check(plan.At(i)->read_ordinal == i);
    Check(std::get<abc::RegisterId>(plan.At(i)->value).value == 7);
  }
  Check(!plan.At(4));
  effects.reads[2] = abc::RegisterId{8};
  Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kSlot);
  effects.reads[2] = abc::RegisterId{7};
  effects.write.reset();
  Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kWrite);
}
void Ranges() {
  // Independent scalar oracle. Move the effect split across the receiver
  // and arguments, including a repeated receiver/argument register.
  for (std::uint16_t n = 0; n <= 8; ++n) {
    for (unsigned first : {6u, 7u, 8u}) {
      SemanticInstruction input{{0}, ReceiverCall{{7}, CallRange{{first}, n}}, {}};
      auto& effect = input.effects.normal_registers;
      effect.write = Accumulator{};
      const unsigned total = n + 2u;
      const auto expected = [first](unsigned i) { return i == 1 ? 7u : first + i - 2; };
      for (unsigned split = 1; split <= total && split <= effect.reads.size(); ++split) {
        effect.read_count = split;
        effect.reads[0] = Accumulator{};
        for (unsigned i = 1; i < split; ++i) effect.reads[i] = abc::RegisterId{expected(i)};
        for (unsigned start = 5; start <= 14; ++start) {
          effect.range = RegisterRange{{start}, total - split};
          bool equal = true;
          for (unsigned i = split; i < total; ++i)
            equal &= expected(i) == start + (i - split);
          const auto result = CallOperands::Build(input);
          if (equal) Check(std::holds_alternative<CallOperands>(result));
          else Check(std::get<CallOperandError>(result) == CallOperandError::kSlot);
        }
      }
    }
  }
  for (const std::uint16_t count : {0, 200, 201, 256, 300, 400, 800, 1024, 8192, 65535}) {
    SemanticInstruction instruction{{0}, OrdinaryCall{CallRange{{0}, count}}, {}};
    auto& effects = instruction.effects.normal_registers;
    effects.read_count = 1;
    effects.reads[0] = Accumulator{};
    effects.range = RegisterRange{{0}, count};
    effects.write = Accumulator{};
    const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
    Check(plan.Count() == count + 1U);
    if (count != 0) {
      const auto last = *plan.At(count);
      Check(last.role == OperandRole::kArgument && last.read_ordinal == count);
      Check(std::get<abc::RegisterId>(last.value).value == count - 1U);
    }
  }
  constexpr std::uint16_t kLargestEncodedRange = UINT16_MAX;
  SemanticInstruction receiver{
      {0}, ReceiverCall{{0}, CallRange{{1}, kLargestEncodedRange}}, {}};
  auto& effect = receiver.effects.normal_registers;
  effect.read_count = 2;
  effect.reads[0] = Accumulator{};
  effect.reads[1] = abc::RegisterId{0};
  effect.range = RegisterRange{{1}, kLargestEncodedRange};
  effect.write = Accumulator{};
  const auto wide = std::get<CallOperands>(CallOperands::Build(receiver));
  unsigned visits = 0;
  Check(wide.View(receiver).MatchWithUnitStrideSuffix(wide.Count(), kLargestEncodedRange,
      [&](auto i, const auto&) { return i == visits++; }));
  Check(visits == 3);
  // Even if the observer includes the receiver in its contiguous range,
  // the provider still has to validate the first argument separately.
  Check(!wide.View(receiver).MatchWithUnitStrideSuffix(wide.Count(), wide.Count() - 1,
      [](auto ordinal, const auto&) { return ordinal != 2; }));
  constexpr std::uint32_t kLastRead = std::uint32_t(kLargestEncodedRange) + 1;
  Check(wide.Count() == kLastRead + 1 &&
        wide.At(kLastRead)->read_ordinal == kLastRead);
  Check(std::get<abc::RegisterId>(wide.At(kLastRead)->value).value ==
        kLargestEncodedRange);
  Check(!wide.At(wide.Count()) && !wide.At(UINT32_MAX));
  // The effect range can also cover the receiver, or the first argument
  // can be in the fixed prefix. Both boundaries must agree independently.
  effect.read_count = 1;
  effect.range = RegisterRange{{0}, kLastRead};
  Check(std::holds_alternative<CallOperands>(CallOperands::Build(receiver)));
  auto& args = std::get<CallRange>(std::get<ReceiverCall>(receiver.operation).arguments);
  args.first.value = 2;
  Check(std::get<CallOperandError>(CallOperands::Build(receiver)) == CallOperandError::kSlot);
  args.first.value = 1;
  effect.read_count = 3;
  effect.reads[2] = abc::RegisterId{1};
  effect.range = RegisterRange{{2}, kLargestEncodedRange - 1};
  Check(std::holds_alternative<CallOperands>(CallOperands::Build(receiver)));
  effect.range->first.value = 3;
  Check(std::get<CallOperandError>(CallOperands::Build(receiver)) == CallOperandError::kSlot);
  effect.range->first.value = 2;
  effect.reads[2] = abc::RegisterId{2};
  Check(std::get<CallOperandError>(CallOperands::Build(receiver)) == CallOperandError::kSlot);
  effect.read_count = 2;
  // Wide semantic effects must not wrap their total down to a valid call.
  receiver.operation = OrdinaryCall{CallRange{{0}, 0}};
  effect.range = RegisterRange{{0}, UINT32_MAX};
  Check(std::get<CallOperandError>(CallOperands::Build(receiver)) ==
        CallOperandError::kCount);
}
void SuperCalls() {
  SemanticInstruction malformed{{0}, SuperRange{{1}, 0, 7}, {}};
  std::get<SuperRange>(malformed.operation).callee = static_cast<SuperCalleeSource>(255);
  malformed.effects.normal_registers.write = Accumulator{};
  Check(std::get<CallOperandError>(CallOperands::Build(malformed)) == CallOperandError::kSlot);
  Check(std::get<OperandViewError>(OperandView::Build(malformed)) == OperandViewError::kMismatch);
  SemanticInstruction explicit_super{{0}, SuperRange{{1}, 0, 7}, {}};
  std::get<SuperRange>(explicit_super.operation).callee = SuperCalleeSource::kAccumulator;
  auto& reads = explicit_super.effects.normal_registers;
  reads.read_count = 1;
  reads.reads[0] = Accumulator{};
  reads.write = Accumulator{};
  const auto direct_input = std::get<CallOperands>(CallOperands::Build(explicit_super));
  Check(direct_input.View(explicit_super).Unresolved().ReadsTarget());
  Check(direct_input.At(0)->role == OperandRole::kConstructor);
  reads.reads[0] = abc::RegisterId{1};
  Check(std::get<CallOperandError>(CallOperands::Build(explicit_super)) == CallOperandError::kSlot);
  for (const std::uint16_t count : {0, 1, 200, 201, 402, 65535}) {
    SemanticInstruction instruction{{0}, SuperRange{{1}, count, 7}, {}};
    auto& effect = instruction.effects.normal_registers;
    effect.range = RegisterRange{{1}, count}; effect.write = Accumulator{};
    const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
    CheckInvocation(instruction, invocation | LanguageEffect::kAllocation);
    Check(plan.Count() == count && !plan.At(count));
    Check(plan.View(instruction).source == ir::TargetSource::kImplicit);
    Check(!plan.View(instruction).Unresolved().ReadsTarget());
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto operand = *plan.At(i);
      Check(operand.role == OperandRole::kArgument && operand.read_ordinal == i);
      Check(std::get<abc::RegisterId>(operand.value).value == i + 1);
    }
    effect.write.reset();
    Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kWrite);
    effect.write = Accumulator{}; effect.range->count++;
    Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kCount);
  }
}
void FixedConstruction() {
  const abc::RegisterId reg{7};
  for (const auto& operation : {SemanticOperation{ApplyConstructorCall{reg, 1}},
                                SemanticOperation{SuperSpread{reg, 2}},
                                SemanticOperation{SuperForward{reg}}}) {
    SemanticInstruction instruction{{24}, operation, {}};
    instruction.origin = abc::CodeOffset{12};
    instruction.effects.exceptional = ExceptionalCompletion::kMayThrow;
    const bool forward = std::holds_alternative<SuperForward>(operation);
    const bool spread = std::holds_alternative<SuperSpread>(operation);
    auto& effect = instruction.effects.normal_registers;
    effect.read_count = forward ? 1 : 2;
    effect.reads[spread ? 1 : 0] = reg;
    effect.reads[spread ? 0 : 1] = Accumulator{};
    effect.write = Accumulator{};
    constexpr auto construction = invocation | LanguageEffect::kAllocation;
    instruction.effects.normal = instruction.effects.before_throw =
        forward ? construction | LanguageEffect::kArgumentsRead : construction;
    const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
    const auto view = plan.View(instruction);
    Check(view.MatchesTransfer(12, ir::TargetSource::kIndirect, false));
    Check(!view.Unresolved().ExactTransfer() && view.effects.abrupt == ir::Completion::kMayThrow);
    Check(plan.Count() == effect.read_count && !plan.At(effect.read_count));
    Check(plan.At(0)->role == OperandRole::kConstructor);
    Check(plan.At(0)->purpose == (forward ? ReadPurpose::kProtocol : ReadPurpose::kOperand));
    if (!forward) Check(plan.At(1)->role == OperandRole::kInput);
    CheckInvocation(instruction, instruction.effects.normal);
    const auto imported = std::get<OperandView>(OperandView::Build(instruction));
    const auto scalar = std::get<ValueOperands>(DescribeValueOperands(instruction));
    Check(imported.Count() == effect.read_count && scalar.count == imported.Count());
    for (unsigned i = 0; i < imported.Count(); ++i) {
      const auto read = *imported.At(i);
      Check(read.read_ordinal == i && scalar.operands[i].read_ordinal == i);
      Check(scalar.operands[i].role == read.role && scalar.operands[i].purpose == read.purpose);
      Check(read.role == plan.At(i)->role && read.purpose == plan.At(i)->purpose);
      Check(std::holds_alternative<Accumulator>(read.value) == (spread == (i == 0)));
    }
    effect.range = RegisterRange{{0}, 0};
    Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kCount);
    effect.range.reset();
    effect.reads[0] = abc::RegisterId{8};
    Check(std::get<OperandViewError>(OperandView::Build(instruction)) == OperandViewError::kMismatch);
    Check(std::get<OperandError>(DescribeValueOperands(instruction)) == OperandError::kReadSlot);
    Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kSlot);
  }
  Check(!CallOperands::EffectsFor(SemanticOperation{NoOperation{}}));
}
void Construction() {
  SemanticInstruction instruction{{0}, ConstructorCall{CallRange{{10}, 3}, {}}, {}};
  auto& effects = instruction.effects.normal_registers;
  effects.range = RegisterRange{{10}, 3};
  effects.write = Accumulator{};
  const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
  Check(plan.Count() == 3 && plan.At(0)->role == OperandRole::kConstructor);
  Check(plan.At(1)->role == OperandRole::kArgument);
  CheckInvocation(instruction, invocation);
  Check(std::get<abc::RegisterId>(plan.At(2)->value).value == 12);
  const abc::RegisterId last{UINT32_MAX};
  std::get<ConstructorCall>(instruction.operation).inputs = CallRange{last, 1};
  effects.range = RegisterRange{last, 1};
  const auto empty = std::get<CallOperands>(CallOperands::Build(instruction));
  Check(empty.Count() == 1 && !empty.At(1));
  Check(std::get<abc::RegisterId>(empty.At(0)->value) == last);
  const abc::RegisterId before_last{UINT32_MAX - 1};
  std::get<ConstructorCall>(instruction.operation).inputs = CallRange{before_last, 2};
  effects.range = RegisterRange{before_last, 2};
  const auto boundary = std::get<CallOperands>(CallOperands::Build(instruction));
  Check(boundary.Count() == 2 && std::get<abc::RegisterId>(boundary.At(1)->value) == last);
  std::get<ConstructorCall>(instruction.operation).inputs.count = 0;
  Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kCount);
  std::get<ConstructorCall>(instruction.operation).inputs =
      CallRange{{std::numeric_limits<std::uint32_t>::max()}, 2};
  Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kCount);
}
}  // namespace
int main() { InvocationForms(); FixedCalls(); Ranges(); Construction(); SuperCalls(); FixedConstruction(); }
