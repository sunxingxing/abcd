// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include "abcd/analysis/register_effect.h"
#include "abcd/analysis/semantic_ir.h"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <vector>

namespace {
void Check(bool value,
           std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.line() << '\n';
    std::abort();
  }
}
bool Same(abcd::analysis::ScalarSlot a, abcd::analysis::ScalarSlot b) {
  const auto* left = std::get_if<abcd::abc::RegisterId>(&a);
  const auto* right = std::get_if<abcd::abc::RegisterId>(&b);
  return left && right ? left->value == right->value : !left && !right;
}
abcd::abc::DecodedInstruction Decode(
    std::initializer_list<std::uint8_t> bytes) {
  return std::get<abcd::abc::DecodedInstruction>(
      abcd::abc::DecodeInstruction(std::span(bytes.begin(), bytes.size()),
                                   abcd::abc::ProfileId::kDynamic1206));
}
}  // namespace
int main() {
  using namespace abcd;
  using namespace analysis;
  const auto store =
      std::get<RegisterEffect>(LiftRegisterEffect(Decode({0x3d, 0}), 3));
  Check(store.read_count == 1 &&
        std::holds_alternative<Accumulator>(store.reads[0]));
  Check(!store.write);
  const auto legacy = std::get<RegisterEffect>(
      LiftRegisterEffect(Decode({0xfc, 0x20, 0, 2}), 3));
  Check(legacy.read_count == 1 &&
        std::get<abc::RegisterId>(legacy.reads[0]).value == 2);
  Check(!legacy.write);
  const ScalarSlot acc = Accumulator{}, reg = abc::RegisterId{2};
  struct Case {
    std::initializer_list<std::uint8_t> code;
    std::vector<ScalarSlot> reads;
    std::optional<ScalarSlot> write;
  };
  const Case cases[]{{{0x60, 2}, {reg}, acc},
                     {{0x61, 2}, {acc}, reg},
                     {{0x45, 2, 2}, {reg}, reg},
                     {{0x0a, 0, 2}, {reg, acc}, acc},
                     {{0x1f, 0}, {acc}, acc},
                     {{0xfc, 7, 2}, {reg}, acc},
                     {{0x26, 0, 2}, {reg, acc}, acc},
                     {{0x37, 0, 2}, {reg, acc}, acc},
                     {{0}, {}, acc},
                     {{0x62, 1, 0, 0, 0}, {}, acc},
                     {{0x3e, 0, 0}, {}, acc},
                     {{0x07, 0, 0, 0}, {}, acc},
                     {{0x42, 0, 0, 0}, {acc}, acc},
                     {{0x43, 0, 0, 0, 2}, {reg, acc}, {}},
                     {{0xdc, 0, 0, 0, 2}, {reg, acc}, {}},
                     {{0x79, 0, 2, 0, 0}, {reg, acc}, {}},
                     {{0x3a, 0, 0, 0}, {acc}, acc},
                     {{0xfc, 29, 2, 0, 0, 0, 0}, {reg}, acc},
                     {{0x29, 0}, {acc}, acc},
                     {{0x2c, 0, 2, 2, 2}, {acc, reg, reg, reg}, acc},
                     {{0x3c, 0}, {}, acc},
                     {{0x09, 2}, {}, acc},
                     {{0x7d, 201}, {}, acc},
                     {{0x7e, 255}, {}, acc},
                     {{0xfd, 0x10, 0xff, 0xff}, {}, acc},
                     {{0xfd, 0x11, 0xff, 0xff}, {}, acc},
                     {{0x69}, {}, {}},
                     {{0xfc, 0}, {}, acc},
                     {{0x70}, {}, acc},
                     {{0xaf}, {}, acc},
                     {{0xad}, {}, acc},
                     {{0x6d}, {}, acc},
                     {{0x6c}, {}, acc},
                     {{0xae}, {}, acc},
                     {{0x6f}, {}, acc},
                     {{0xb0}, {}, {}},
                     {{0x66}, {acc}, acc},
                     {{0x36, 2}, {reg}, acc},
                     {{0x67, 0}, {acc}, acc},
                     {{0xab, 0, 0}, {acc}, acc},
                     {{0xd7, 0}, {acc}, acc},
                     {{0x68, 0, 2}, {reg}, acc},
                     {{0xac, 0, 0, 2}, {reg}, acc},
                     {{0xfc, 0x02, 2, 3}, {reg, abc::RegisterId{3}}, acc},
                     {{0xd8, 0, 0, 0, 0, 0}, {acc}, acc},
                     {{0xd9, 0, 0, 0, 0, 0, 2}, {reg, acc}, {}},
                     {{0xda, 0, 0, 0, 0, 0}, {acc}, acc},
                     {{0xfe, 6, 2, 3}, {reg, abc::RegisterId{3}}, {}},
                     {{0xfe, 9, 0, 0}, {acc}, {}},
                     {{0x33, 0, 0, 0, 0}, {}, acc},
                     {{0x34, 0, 0, 0, 0}, {acc}, acc},
                     {{0x74, 0, 0, 0, 0, 0}, {}, acc},
                     {{0xbe, 0, 0, 0, 0, 0}, {acc}, acc},
                     {{0x35, 0, 0, 0, 0, 0, 0, 0, 2}, {reg}, acc},
                     {{0x75, 0, 0, 0, 0, 0, 0, 0, 0, 2}, {reg}, acc},
                     {{0xdb, 0, 0, 0, 2}, {reg, acc}, {}},
                     {{0xbc, 0, 1, 2, 3},
                      {abc::RegisterId{0}, abc::RegisterId{1}, reg,
                       abc::RegisterId{3}, acc}, acc},
                     {{0xfb, 1, 0, 1, 2},
                      {abc::RegisterId{1}, reg, acc}, {}},
                     {{0xfb, 2, 0, 0, 0, 0, 0, 2}, {reg, acc}, {}},
                     {{0xfb, 5, 0, 0, 0, 0, 0, 2}, {reg, acc}, {}},
                     {{0xfb, 7, 0, 0, 0, 0, 0, 0, 0, 0, 2}, {reg}, acc},
                     {{0xfc, 0x12, 0, 0, 0, 0, 0, 0, 2, 3},
                      {reg, abc::RegisterId{3}}, acc},
                     {{0x4f, 0}, {acc}, {}},
                     {{0x4d, 0}, {}, {}},
                     {{0x64}, {acc}, {}},
                     {{0x65}, {}, {}},
                     {{0xfe, 0}, {acc}, {}},
                     {{0xd5}, {}, {}}};
  abc::DecodedInstruction text{};
  text.opcode = abc::Opcode::kLDA_STR_ID16;
  text.operand_count = 1;
  text.operands[0].kind = abc::OperandKind::kString;
  const auto lift_text = [&] {
    return LiftSemanticInstruction({{0}, text}, abc::ProfileId::kDynamic1206, 4);
  };
  text.operands[0].raw_bits = UINT16_MAX;
  Check(std::holds_alternative<SemanticInstruction>(lift_text()));
  text.operands[0].raw_bits++;
  Check(std::get<SemanticFailure>(lift_text()).kind == SemanticError::kMalformedInstruction);
  text.operand_count = 0;
  Check(std::get<SemanticFailure>(lift_text()).kind == SemanticError::kMalformedInstruction);
  std::size_t compared = 0;
  for (const auto& item : cases) {
    auto decoded = Decode(item.code);
    for (const bool flip_flags : {false, true}) {
      if (flip_flags) {
        decoded.accumulator_read = !decoded.accumulator_read;
        decoded.accumulator_write = !decoded.accumulator_write;
        for (auto& operand : decoded.operands)
          operand.access = abc::OperandAccess::kReadWrite;
      }
      const auto effect =
          std::get<RegisterEffect>(LiftRegisterEffect(decoded, 4));
      Check(effect.read_count == item.reads.size() && !effect.range);
      const auto lifted = LiftSemanticInstruction({{0}, decoded}, abc::ProfileId::kDynamic1206, 4);
      if (const auto* semantic = std::get_if<SemanticInstruction>(&lifted)) {
        const auto& actual = semantic->effects.normal_registers;
        Check(actual.read_count == effect.read_count && !actual.range);
        for (std::size_t i = 0; i < effect.read_count; ++i)
          Check(Same(actual.reads[i], effect.reads[i]));
        Check(actual.write.has_value() == effect.write.has_value());
        if (effect.write) Check(Same(*actual.write, *effect.write));
        ++compared;
      }
      // Reads are a conservative may-read set, not evaluation order
      // (register_effect.h): compare them as a multiset.
      std::array<bool, kFixedRegisterReads> matched{};
      for (const auto& expected : item.reads) {
        bool found = false;
        for (std::size_t i = 0; i < effect.read_count && !found; ++i)
          if (!matched[i] && Same(effect.reads[i], expected)) matched[i] = found = true;
        Check(found);
      }
      Check(effect.write.has_value() == item.write.has_value());
      if (item.write) Check(Same(*effect.write, *item.write));
    }
    decoded.operand_count = UINT8_MAX;
    Check(std::get<ScalarError>(LiftRegisterEffect(decoded, 4)) ==
          ScalarError::kMalformedInstruction);
  }
  Check(compared > 0);
  const auto range = std::get<RegisterEffect>(
      LiftRegisterEffect(Decode({0x73, 0, 255, 255}), 510));
  Check(range.read_count == 1 && Same(range.reads[0], acc));
  Check(range.range->first.value == 255 && range.range->count == 255);
  Check(Same(*range.write, acc));
  Check(
      std::get<RegisterEffect>(LiftRegisterEffect(Decode({0x73, 0, 0, 255}), 0))
          .range->count == 0);
  for (const auto code : {std::initializer_list<std::uint8_t>{0x60, 2},
                          {0xfc, 0x20, 0, 2},
                          {0x68, 0, 2},
                          {0xac, 0, 0, 2},
                          {0xfc, 0x02, 2, 3},
                          {0xd9, 0, 0, 0, 0, 0, 2},
                          {0xfe, 6, 2, 2},
                          {0x43, 0, 0, 0, 2},
                          {0xfc, 29, 2, 0, 0, 0, 0},
                          {0x35, 0, 0, 0, 0, 0, 0, 0, 2},
                          {0xbc, 0, 1, 2, 3},
                          {0xfb, 1, 0, 1, 2},
                          {0xfb, 2, 0, 0, 0, 0, 0, 2},
                          {0xfb, 5, 0, 0, 0, 0, 0, 2},
                          {0xfb, 7, 0, 0, 0, 0, 0, 0, 0, 0, 2},
                          {0xfc, 0x12, 0, 0, 0, 0, 0, 0, 2, 3},
                          {0x2a, 0, 2}})
    Check(std::get<ScalarError>(LiftRegisterEffect(Decode(code), 2)) ==
          ScalarError::kRegisterRange);
  // Non-executable on the pinned runtime (non_executable.h), so no lifter
  // admits them. The forms used before (WIDE_CALLRANGE, DEPRECATED_LDOBJBYVALUE,
  // LDNEWTARGET) are supported operations now.
  for (const auto code : {std::initializer_list<std::uint8_t>{0x52, 0},
                          {0x9d, 0, 0}, {0x54, 0}})
    Check(std::get<ScalarError>(LiftRegisterEffect(Decode(code), 2)) ==
          ScalarError::kUnsupportedOpcode);
}
