#include "abcd/analysis/lexical.h"
#include "abcd/analysis/exception_ssa.h"
#include "abcd/analysis/semantic_ir.h"
#include "../../support/analysis/ssa_fixture.h"

#include <cstdlib>
#include <vector>

namespace {
void Check(bool condition) {
  if (!condition) std::abort();
}
abcd::abc::DecodedInstruction Decode(
    std::initializer_list<std::uint8_t> bytes) {
  const std::vector<std::uint8_t> storage(bytes);
  return std::get<abcd::abc::DecodedInstruction>(abcd::abc::DecodeInstruction(
      storage, abcd::abc::ProfileId::kDynamic1206));
}
bool WritesAccumulator(const abcd::analysis::RegisterEffect& effect) {
  return effect.write && std::holds_alternative<abcd::analysis::Accumulator>(*effect.write);
}
abcd::analysis::SemanticInstruction Lift(const abcd::abc::DecodedInstruction& decoded) {
  abcd::abc::BodyInstruction instruction;
  instruction.decoded = decoded;
  return std::get<abcd::analysis::SemanticInstruction>(abcd::analysis::LiftSemanticInstruction(
      instruction, abcd::abc::ProfileId::kDynamic1206, 0));
}
void SendableEnvironment() {
  using namespace abcd::analysis;
  for (auto bytes : {std::initializer_list<std::uint8_t>{0xfb, 0x0b, 201},
                     {0xfb, 0x0c, 201, 0}}) {
    const auto decoded = Decode(bytes);
    const auto push = Lift(decoded);
    Check(std::get<PushSendableEnvironment>(push.operation).slots == 201);
    const auto& effects = push.effects;
    Check(effects.normal_registers.read_count == 0 && WritesAccumulator(effects.normal_registers));
    Check(effects.exceptional == ExceptionalCompletion::kMayThrow &&
          effects.exception_cause == ExceptionCause::kResourceExhaustion);
    Check(effects.before_throw == (LanguageEffect::kModuleRead | LanguageEffect::kAllocation));
    Check(effects.normal == (effects.before_throw | LanguageEffect::kModuleWrite));
  }
  for (auto bytes : {std::initializer_list<std::uint8_t>{0xfb, 0x10, 0x43},
                     {0xfb, 0x11, 3, 4}, {0xfb, 0x12, 3, 0, 4, 0}}) {
    const auto load = Lift(Decode(bytes));
    const auto address = std::get<SendableLoad>(load.operation).address;
    Check(address.depth.value == 3 && address.slot.value == 4);
    Check(load.effects.normal == (LanguageEffect::kModuleRead | LanguageEffect::kLexicalRead));
    Check(load.effects.exceptional == ExceptionalCompletion::kImpossible &&
          load.effects.normal_registers.read_count == 0 &&
          WritesAccumulator(load.effects.normal_registers));
  }
  for (auto bytes : {std::initializer_list<std::uint8_t>{0xfb, 0x0d, 0x43},
                     {0xfb, 0x0e, 3, 4}, {0xfb, 0x0f, 3, 0, 4, 0}}) {
    const auto store = Lift(Decode(bytes));
    const auto address = std::get<SendableStore>(store.operation).address;
    Check(address.depth.value == 3 && address.slot.value == 4);
    Check(store.effects.normal == (LanguageEffect::kModuleRead | LanguageEffect::kLexicalWrite));
    Check(store.effects.exceptional == ExceptionalCompletion::kImpossible &&
          store.effects.normal_registers.read_count == 1 &&
          std::holds_alternative<Accumulator>(store.effects.normal_registers.reads[0]) &&
          !store.effects.normal_registers.write);
  }
  const auto self = Lift(Decode({0xfb, 0x08, 0x34, 0x12}));
  Check(std::get<SendableClassLoad>(self.operation).depth.value == 0x1234);
  Check(self.effects.normal == LanguageEffect::kEnvironmentRead &&
        self.effects.exceptional == ExceptionalCompletion::kImpossible &&
        WritesAccumulator(self.effects.normal_registers));
  auto invalid = Decode({0xfb, 0x10, 0x43});
  invalid.operands[1].raw_bits = 16;
  Check(std::get<LexicalError>(LiftLexicalInstruction(invalid, 0)) == LexicalError::kMalformedInstruction);
  invalid = Decode({0xfb, 0x08, 0, 0});
  invalid.operand_count = 0;
  Check(std::get<LexicalError>(LiftLexicalInstruction(invalid, 0)) == LexicalError::kMalformedInstruction);
}
void SendableAllocationEdges() {
  using namespace abcd::analysis;
  auto body = abcd::test::Body({0x00, 0xfb, 0x0b, 1, 0x65, 0x65});
  abcd::abc::TryRegion region;
  region.offset = {1};
  region.length = 3;
  region.handler_count = 1;
  abcd::abc::CatchHandler handler;
  handler.offset = {5};
  handler.length = 1;
  body.tries = {region};
  body.handlers = {handler};
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abcd::abc::ProfileId::kDynamic1206, 0));
  IdfQuota quota{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 0, quota));
  bool found = false;
  for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
    const auto& before = flow.nodes[i];
    if (before.phase != ExceptionPhase::kBefore || flow.instructions[before.instruction.value].pc.value != 1)
      continue;
    found = true;
    Check(before.successor_count == 2 && !ssa.Write({i}));
    for (std::uint8_t e = 0; e < before.successor_count; ++e) {
      const auto edge = before.successors[e];
      const auto& target = flow.nodes[edge.target.value];
      const auto written = ssa.Write(edge.target);
      Check(written && std::holds_alternative<Accumulator>(ssa.Values()[written->value].slot));
      if (edge.kind == ExceptionArcKind::kException) {
        Check(target.phase == ExceptionPhase::kCatch && flow.instructions[target.instruction.value].pc.value == 5);
      } else {
        Check(target.phase == ExceptionPhase::kCommit && target.instruction == before.instruction);
      }
    }
  }
  Check(found);
}
}  // namespace
int main() {
  using namespace abcd::analysis;
  for (auto bytes : {std::initializer_list<std::uint8_t>{0x3c, 0x43},
                     {0x8a, 3, 4},
                     {0xfd, 0x0c, 3, 0, 4, 0}}) {
    const auto load =
        std::get<LexicalLoad>(LiftLexicalInstruction(Decode(bytes), 0));
    Check(load.address.depth.value == 3 && load.address.slot.value == 4);
  }
  for (auto bytes : {std::initializer_list<std::uint8_t>{0x3d, 0x43},
                     {0x8b, 3, 4},
                     {0xfd, 0x0d, 3, 0, 4, 0}}) {
    const auto store =
        std::get<LexicalStore>(LiftLexicalInstruction(Decode(bytes), 0));
    Check(store.address.depth.value == 3 && store.address.slot.value == 4);
    Check(std::holds_alternative<Accumulator>(store.value));
  }
  for (auto bytes : {std::initializer_list<std::uint8_t>{0xfc, 0x20, 0x43, 2},
                     {0xfc, 0x21, 3, 4, 2},
                     {0xfc, 0x22, 3, 0, 4, 0, 2}}) {
    const auto decoded = Decode(bytes);
    const auto store =
        std::get<LexicalStore>(LiftLexicalInstruction(decoded, 3));
    Check(store.address.depth.value == 3 && store.address.slot.value == 4);
    Check(std::get<abcd::abc::RegisterId>(store.value).value == 2);
    Check(std::get<LexicalError>(LiftLexicalInstruction(decoded, 2)) ==
          LexicalError::kRegisterRange);
  }
  for (auto bytes : {std::initializer_list<std::uint8_t>{0x09, 201},
                     {0xfd, 2, 201, 0},
                     {0xb6, 201, 0x34, 0x12},
                     {0xfd, 3, 201, 0, 0x34, 0x12}}) {
    const auto decoded = Decode(bytes);
    const auto push =
        std::get<PushEnvironment>(LiftLexicalInstruction(decoded, 0));
    Check(push.slots == 201);
    Check(push.scope.has_value() == (decoded.operand_count == 2));
    if (push.scope) Check(push.scope->value == 0x1234);
    auto malformed = decoded;
    malformed.operands[0].raw_bits = UINT64_MAX;
    Check(std::get<LexicalError>(LiftLexicalInstruction(malformed, 0)) ==
          LexicalError::kMalformedInstruction);
  }
  Check(std::holds_alternative<PopEnvironment>(
      LiftLexicalInstruction(Decode({0x69}), 0)));
  Check(std::holds_alternative<PopEnvironment>(
      LiftLexicalInstruction(Decode({0xfc, 1}), 0)));
  Check(std::holds_alternative<CurrentEnvironment>(
      LiftLexicalInstruction(Decode({0xfc, 0}), 0)));
  Check(std::get<LexicalError>(LiftLexicalInstruction(Decode({0}), 0)) ==
        LexicalError::kUnsupportedOpcode);
  const auto wide = std::get<LexicalLoad>(
      LiftLexicalInstruction(Decode({0xfd, 0x0c, 0xff, 0xff, 0xff, 0xff}), 0));
  Check(wide.address.depth.value == 65535 && wide.address.slot.value == 65535);
  for (const std::uint16_t count : {0, 200, 201, 65535}) {
    const auto push = std::get<PushEnvironment>(LiftLexicalInstruction(
        Decode({0xfd, 2, static_cast<std::uint8_t>(count),
                static_cast<std::uint8_t>(count >> 8)}),
        0));
    Check(push.slots == count && !push.scope);
  }
  auto malformed = Decode({0x3c, 0});
  malformed.operands[0].raw_bits = 16;
  Check(std::get<LexicalError>(LiftLexicalInstruction(malformed, 0)) ==
        LexicalError::kMalformedInstruction);
  malformed = Decode({0xb6, 0, 0, 0});
  malformed.operands[1].kind = abcd::abc::OperandKind::kString;
  Check(std::get<LexicalError>(LiftLexicalInstruction(malformed, 0)) ==
        LexicalError::kMalformedInstruction);
  malformed = Decode({0x69});
  malformed.operand_count = 1;
  Check(std::get<LexicalError>(LiftLexicalInstruction(malformed, 0)) ==
        LexicalError::kMalformedInstruction);
  SendableEnvironment();
  SendableAllocationEdges();
}
