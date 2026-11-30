#include "abcd/analysis/private_property.h"
#include "abcd/analysis/semantic_ir.h"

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
  }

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
