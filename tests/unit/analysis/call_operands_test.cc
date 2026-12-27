// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "call_operands.h"
#include "abcd/analysis/exception_edge.h"

#include <cstdlib>
#include <limits>

namespace {
using namespace abcd;
using namespace abcd::analysis;
void Check(bool condition) { if (!condition) std::abort(); }
void FixedCalls() {
  CallRegisters arguments{{abc::RegisterId{7}, abc::RegisterId{7}}, 2};
  SemanticInstruction instruction{{0}, ReceiverCall{{7}, arguments}, {}};
  auto& effects = instruction.effects.normal_registers;
  effects.read_count = 4;
  effects.reads = {Accumulator{}, abc::RegisterId{7}, abc::RegisterId{7}, abc::RegisterId{7}};
  effects.write = Accumulator{};
  const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
  Check(plan.Count() == 4);
  instruction.pc = abc::CodeOffset{16};
  instruction.origin = abc::CodeOffset{8};
  instruction.effects.exceptional = ExceptionalCompletion::kMayThrow;
  const auto view = plan.View(instruction);
  Check(view.Unresolved().ReadsTarget() && !view.Unresolved().ExactTransfer());
  Check(view.Unresolved().linkage == ir::TargetOwner::kUnknown);
  Check(view.site.position == 16 && view.MatchesTransfer(8, ir::TargetSource::kIndirect, false));
  Check(!view.MatchesTransfer(16, ir::TargetSource::kIndirect, false));
  Check(view.HasLocalContinuation() && view.effects.abrupt == ir::Completion::kMayThrow);
  using G = ir::CallGuarantee;
  const auto may = ir::CallContract::FromCompletion(view.effects.abrupt);
  Check(may.Proves(G::kNoFault) && !may.Proves(G::kNoThrow) && !may.Proves(G::kTerminates));
  ExceptionDispatch dispatch;
  dispatch.spans.push_back({{16}, {18}, {{0}, {0}, {24}}});
  const auto caught = ResolveExceptionEdge(instruction, dispatch);
  Check(caught && caught->target && caught->target->handler_pc.value == 24);
  Check(std::holds_alternative<PendingException>(caught->exception));
  instruction.effects.exceptional = ExceptionalCompletion::kAlwaysThrow;
  Check(!plan.View(instruction).HasLocalContinuation());
  const auto propagated = ResolveExceptionEdge(instruction, {});
  Check(propagated && !propagated->target);
  instruction.effects.exceptional = ExceptionalCompletion::kImpossible;
  Check(!ResolveExceptionEdge(instruction, dispatch));
  Check(plan.View(instruction).HasLocalContinuation());
  Check(!ir::CallContract::FromCompletion(plan.View(instruction).effects.abrupt)
             .Proves(G::kTerminates));
  Check(!ir::CallContract::FromCompletion(ir::Completion::kImpossible)
             .Proves(ir::CallGuarantee::kNoMemoryWrite));
  instruction.effects.exceptional = ExceptionalCompletion::kMayThrow;
  Check(view.MatchReads(4, [](auto ordinal, const auto& read) { return ordinal == read.read_ordinal; }));
  Check(!view.MatchReads(3, [](auto, const auto&) { return true; }));
  Check(!view.MatchReads(4, [](auto ordinal, const auto&) { return ordinal != 2; }));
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
  constexpr std::uint32_t kLastRead = std::uint32_t(kLargestEncodedRange) + 1;
  Check(wide.Count() == kLastRead + 1 &&
        wide.At(kLastRead)->read_ordinal == kLastRead);
  Check(std::get<abc::RegisterId>(wide.At(kLastRead)->value).value ==
        kLargestEncodedRange);
  Check(!wide.At(wide.Count()) && !wide.At(UINT32_MAX));
  // Wide semantic effects must not wrap their total down to a valid call.
  receiver.operation = OrdinaryCall{CallRange{{0}, 0}};
  effect.range = RegisterRange{{0}, UINT32_MAX};
  Check(std::get<CallOperandError>(CallOperands::Build(receiver)) ==
        CallOperandError::kCount);
}
void SuperCalls() {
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
void Construction() {
  SemanticInstruction instruction{{0}, ConstructorCall{CallRange{{10}, 3}, {}}, {}};
  auto& effects = instruction.effects.normal_registers;
  effects.range = RegisterRange{{10}, 3};
  effects.write = Accumulator{};
  const auto plan = std::get<CallOperands>(CallOperands::Build(instruction));
  Check(plan.Count() == 3 && plan.At(0)->role == OperandRole::kConstructor);
  Check(plan.At(1)->role == OperandRole::kArgument);
  Check(std::get<abc::RegisterId>(plan.At(2)->value).value == 12);
  std::get<ConstructorCall>(instruction.operation).inputs.count = 0;
  Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kCount);
  std::get<ConstructorCall>(instruction.operation).inputs =
      CallRange{{std::numeric_limits<std::uint32_t>::max()}, 2};
  Check(std::get<CallOperandError>(CallOperands::Build(instruction)) == CallOperandError::kCount);
}
}  // namespace
int main() { FixedCalls(); Ranges(); Construction(); SuperCalls(); }
