#include "abcd/analysis/private_property.h"
#include "abcd/analysis/environment_slot_writes.h"
#include "abcd/analysis/exception_flow.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace {
void Check(bool value) {
  if (!value) std::abort();
}
template <std::size_t N>
abcd::abc::DecodedInstruction Decode(const std::array<std::uint8_t, N>& bytes) {
  return std::get<abcd::abc::DecodedInstruction>(
      abcd::abc::DecodeInstruction(bytes, abcd::abc::ProfileId::kDynamic1301));
}
}  // namespace

int main() {
  using namespace abcd;
  using namespace analysis;
  const auto read = Decode(
      std::array<std::uint8_t, 6>{0xd8, 4, 0x34, 0x12, 0x78, 0x56});
  const auto loaded = std::get<PrivateLoad>(LiftPrivateProperty(read, 2));
  Check(loaded.name.inline_cache == 4 && loaded.name.level == 0x1234 &&
        loaded.name.slot == 0x5678);
  const auto store = Decode(
      std::array<std::uint8_t, 7>{0xd9, 4, 0x34, 0x12, 0x78, 0x56, 1});
  const auto stored = std::get<PrivateStore>(LiftPrivateProperty(store, 2));
  Check(stored.name.level == loaded.name.level && stored.object.value == 1);
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(store, 1)) ==
        PrivatePropertyError::kRegisterRange);
  const auto test = Decode(
      std::array<std::uint8_t, 6>{0xda, 4, 0x34, 0x12, 0x78, 0x56});
  Check(std::holds_alternative<PrivateHas>(LiftPrivateProperty(test, 2)));
  auto malformed = store;
  malformed.operands[3].kind = abc::OperandKind::kImmediate;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 2)) ==
        PrivatePropertyError::kMalformedInstruction);
  malformed = read;
  malformed.operands[1].raw_bits = 0x10000;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 2)) ==
        PrivatePropertyError::kMalformedInstruction);
  malformed = test;
  malformed.operand_count = 2;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 2)) ==
        PrivatePropertyError::kMalformedInstruction);
  const auto unrelated = Decode(std::array<std::uint8_t, 1>{0x64});
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(unrelated, 2)) ==
        PrivatePropertyError::kUnsupportedOpcode);

  const auto create = Decode(
      std::array<std::uint8_t, 6>{0xfb, 4, 3, 0, 0xcc, 0x0e});
  const auto creation = std::get<CreatePrivateNames>(LiftPrivateProperty(create, 0));
  Check(creation.fields == 3 && creation.methods.value == 3788);
  const auto effect = std::get<RegisterEffect>(LiftRegisterEffect(create, 0));
  Check(!effect.write && !effect.range && effect.read_count == 0);
  malformed = create;
  malformed.operands[1].kind = abc::OperandKind::kImmediate;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 0)) ==
        PrivatePropertyError::kMalformedInstruction);
  malformed = create;
  malformed.operands[0].raw_bits = 0x10000;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 0)) ==
        PrivatePropertyError::kMalformedInstruction);

  const auto define = Decode(
      std::array<std::uint8_t, 8>{0xfb, 5, 3, 0, 0, 2, 0, 1});
  for (const auto& instruction : {create, read, store, test, define}) {
    const auto result = LiftSemanticInstruction({{25}, instruction},
        abc::ProfileId::kDynamic1301, 2);
    const auto failure = std::get<SemanticFailure>(result);
    Check(failure.kind == SemanticError::kUnprovedPrivateName && failure.pc.value == 25);
    const auto observed = std::get<SemanticInstruction>(LiftSemanticInstruction(
        {{25}, instruction}, abc::ProfileId::kDynamic1301, 2, nullptr, PrivateNameUse::kObserve));
    Check(std::holds_alternative<PrivateNameOperation>(observed.operation));
    Check(ObservesCurrentEnvironment(observed.effects.normal));
    Check(observed.effects.exceptional == ExceptionalCompletion::kMayThrow);
    Check(observed.pc.value == 25);
    const auto expected = std::get<RegisterEffect>(LiftRegisterEffect(instruction, 2));
    const auto& registers = observed.effects.normal_registers;
    Check(registers.read_count == expected.read_count &&
          registers.write.has_value() == expected.write.has_value());
    if (expected.write)
      Check(std::holds_alternative<Accumulator>(*registers.write));
    for (std::size_t i = 0; i < expected.read_count; ++i) {
      const auto* expected_register = std::get_if<abc::RegisterId>(&expected.reads[i]);
      if (expected_register) Check(std::get<abc::RegisterId>(registers.reads[i]) == *expected_register);
      else Check(std::holds_alternative<Accumulator>(registers.reads[i]));
    }
  }

  const auto push = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kNEWLEXENV_IMM8), 4});
  const auto exit = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(
      abc::Opcode::kRETURNUNDEFINED)});
  const abc::CodeOffset creation_pc{push.size};
  const abc::CodeOffset exit_pc{static_cast<std::uint32_t>(creation_pc.value + create.size)};
  const abc::CodeOffset catch_pc{exit_pc.value + exit.size};
  const abc::MethodBody body{
      {{{}, push, {}}, {creation_pc, create, {}}, {exit_pc, exit, {}}, {catch_pc, exit, {}}},
      {{creation_pc, create.size, 0, 1}}, {{{}, catch_pc, exit.size}}};
  const auto source = BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 2);
  Check(std::get<SemanticFailure>(source).kind == SemanticError::kUnprovedPrivateName);
  const auto observation = BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 2, {}, {},
      nullptr, {}, {}, PrivateNameUse::kObserve);
  const auto& flow = std::get<ExceptionFlow>(observation);
  const auto event = std::ranges::find_if(flow.nodes, [](const auto& node) {
    return node.instruction.value == 1 && node.phase == ExceptionPhase::kBefore;
  });
  Check(event != flow.nodes.end() && event->exception && event->exception->target &&
        event->exception->target->handler_pc == catch_pc && event->successor_count == 2);
  Check(event->successors[0].kind == ExceptionArcKind::kNormal &&
        flow.nodes[event->successors[0].target.value].phase == ExceptionPhase::kCommit);
  Check(event->successors[1].kind == ExceptionArcKind::kException &&
        flow.nodes[event->successors[1].target.value].phase == ExceptionPhase::kCatch);
  const auto& instruction = flow.instructions[1];
  const auto& operation = std::get<PrivateNameOperation>(instruction.operation);
  Check(std::get<CreatePrivateNames>(operation).fields == 3);
  const auto possible_writes = static_cast<std::uint16_t>(instruction.effects.before_throw);
  Check((possible_writes & static_cast<std::uint16_t>(LanguageEffect::kLexicalWrite)) != 0);
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const ExceptionNodeId site{static_cast<std::uint32_t>(event - flow.nodes.begin())};
  Check(frames.AllocationBefore(site).has_value());
  const EnvironmentSlotCheck demand[]{{site, {}, {0}}};
  const auto writes = AnalyzeEnvironmentSlotWrites(flow, frames, {}, {}, {}, demand);
  const auto& at_creation = std::get<EnvironmentSlotWrites>(writes).uses;
  Check(at_creation.size() == 1 && at_creation.front().writer == EnvironmentSlotWriter::kAllocation);

  abc::PrivateClassBuffer methods;
  methods.methods.push_back({{100}, abc::ClassMethodKind::kGetter, 0});
  methods.methods.push_back({{101}, abc::ClassMethodKind::kSetter, 1});
  methods.instance_methods = 1;
  const auto hole = ValueKinds::Hole();
  const std::array slots{ValueKinds::Defined(), hole, ValueKinds::Unknown(), hole, hole, hole, hole};
  const PushEnvironment frame{slots.size(), {}};
  const auto window = std::get<PrivateNameWindow>(
      ProvePrivateNameWindow(creation, methods, frame, slots));
  Check(window.first.value == 1 && window.fields == 3 && window.methods == 2 &&
        window.instance_brand && window.instance_brand->value == 6);

  auto uncertain = slots;
  uncertain[0] = ValueKinds::Language().Join(hole);
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, frame, uncertain)) ==
        PrivateNameWindowError::kUnprovedFirstHole);
  uncertain[0] = ValueKinds{};
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, frame, uncertain)) ==
        PrivateNameWindowError::kUnprovedFirstHole);
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, {6, {}},
            std::span(slots).first(6))) == PrivateNameWindowError::kSlotRange);
  methods.instance_methods = 0;
  Check(!std::get<PrivateNameWindow>(ProvePrivateNameWindow(creation, methods, {6, {}},
            std::span(slots).first(6))).instance_brand);
  const std::array full{ValueKinds::Defined()};
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, {}, {1, {}}, full)) ==
        PrivateNameWindowError::kSlotRange);
  Check(std::get<PrivateNameWindow>(ProvePrivateNameWindow({0, {}}, {}, {1, {}}, full)).first.value == 1);
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, {5, {}}, slots)) ==
        PrivateNameWindowError::kInput);
}
