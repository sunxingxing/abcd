// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "operand_view.h"
#include "abcd/analysis/value_import.h"

#include "analysis/ssa_fixture.h"

int main() {
  using namespace abcd;
  using namespace abcd::analysis;
  // Matching operation and effect are insufficient if either the last
  // register or the number of occurrences wraps around.
  const auto rest = [](std::uint32_t first, std::uint32_t count) {
    SemanticInstruction instruction{{0}, ObjectRest{{3}, {first}, count}, {}};
    auto& reads = instruction.effects.normal_registers;
    reads.read_count = 1;
    reads.reads[0] = abc::RegisterId{3};
    reads.range = RegisterRange{{first}, count};
    reads.write = Accumulator{};
    return OperandView::Build(instruction);
  };
  for (auto invalid : {rest(0, 0), rest(UINT32_MAX, 2), rest(0, UINT32_MAX)})
    test::Check(std::get<OperandViewError>(invalid) == OperandViewError::kMismatch);
  const auto boundary = std::get<OperandView>(rest(UINT32_MAX - 1, 2));
  test::Check(boundary.Count() == 3 && !boundary.At(3));
  test::Check(std::get<abc::RegisterId>(boundary.At(2)->value).value == UINT32_MAX);
  const auto wide = std::get<OperandView>(rest(3, 65536));
  test::Check(wide.Count() == 65537 && wide.At(65536)->read_ordinal == 65536);
  const auto body = test::Body({
      static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  for (const std::uint32_t count : {0u, 1u, 200u, 201u, 65536u}) {
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(
        2, count + 3, {true, true, true, true}));
    const auto built = BuildSemanticMethod(body, abc::ProfileId::kDynamic1206,
        frame.registers, {}, &frame);
    const auto& method = std::get<SemanticMethod>(built);
    auto instruction = method.instructions[0];
    const auto described = OperandView::Build(instruction);
    test::Check(std::holds_alternative<OperandView>(described));
    const auto& view = std::get<OperandView>(described);
    test::Check(view.Count() == count);
    const auto imported = OperandView::ForImport(instruction);
    test::Check(imported.Count() == count && !imported.At(count));
    const auto returned = OperandView::ForImport(method.instructions[1]);
    test::Check(returned.Count() == 1 && !returned.Write() && !returned.At(1));
    test::Check(returned.At(0)->role == OperandRole::kReturnValue &&
        returned.At(0)->read_ordinal == 0);
    test::Check(view.Write() && std::holds_alternative<Accumulator>(*view.Write()));
    const auto reads = method.ssa.Reads({0});
    test::Check(reads.size() == view.Count());
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto operand = view.At(i);
      test::Check(operand && operand->role == OperandRole::kArgument &&
          operand->purpose == ReadPurpose::kProtocol && operand->read_ordinal == i);
      test::Check(std::get<abc::RegisterId>(operand->value).value ==
          frame.first_parameter.value + i);
      test::Check(operand->read_ordinal == reads[i].ordinal);
      test::Check(std::get<abc::RegisterId>(operand->value) ==
          std::get<abc::RegisterId>(method.ssa.Values()[reads[i].value.value].slot));
    }
    test::Check(!view.At(count) && !view.At(UINT32_MAX));
    const auto valid = instruction;
    const auto rejected = [&] {
      test::Check(std::get<OperandViewError>(OperandView::Build(instruction)) ==
          OperandViewError::kMismatch);
      try {
        static_cast<void>(OperandView::ForImport(instruction));
        test::Check(false);
      } catch (const ValueImportFailure& failure) {
        test::Check(failure.kind == ValueImportError::kOperandMismatch && failure.pc == instruction.pc);
      }
      instruction = valid;
    };
    ++instruction.effects.normal_registers.range->first.value;
    rejected();
    ++instruction.effects.normal_registers.range->count;
    rejected();
    instruction.effects.normal_registers.range.reset();
    rejected();
    instruction.effects.normal_registers.read_count = 1;
    rejected();
    instruction.effects.normal_registers.write = abc::RegisterId{0};
    rejected();
    instruction.effects.normal_registers.write.reset();
    rejected();
    instruction.effects.normal = LanguageEffect::kNone;
    rejected();
    instruction.effects.before_throw = LanguageEffect::kNone;
    rejected();
    instruction.effects.exceptional = ExceptionalCompletion::kImpossible;
    rejected();
  }
  // The view stays compact at the pinned MethodLiteral count limit. Only
  // later admitted SSA/use construction may expand these occurrences.
  constexpr std::uint32_t kRuntimeCountMax = (1u << 28) - 1;
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(
      0, kRuntimeCountMax, {false, false, true, false}));
  const auto instruction = std::get<SemanticInstruction>(LiftSemanticInstruction(
      body.instructions[0], abc::ProfileId::kDynamic1206, frame.registers, &frame));
  const auto plan = std::get<OperandView>(OperandView::Build(
      instruction));
  test::Check(plan.Count() == kRuntimeCountMax);
  test::Check(plan.At(kRuntimeCountMax - 1)->read_ordinal == kRuntimeCountMax - 1);
  test::Check(!plan.At(kRuntimeCountMax));
}
