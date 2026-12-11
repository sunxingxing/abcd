// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/object_descriptors.h"
#include "../../../src/source/staged_literal_names.h"

#include <algorithm>
#include <array>
#include <iostream>

#include "analysis/ssa_fixture.h"
using namespace abcd;
using namespace abcd::source;
namespace {
AccessorDefinition Getter(std::uint32_t n) { return {analysis::OpId{n}, {}}; }
AccessorDefinition Setter(std::uint32_t n) { return {{}, analysis::OpId{n}}; }
ObjectDescriptorState Fold(std::span<const ObjectDescriptorUpdate> updates) {
  return std::get<ObjectDescriptorState>(FoldObjectDescriptors(updates));
}
void CheckResidualBufferIdentity() {
  analysis::ValueProgram original;
  original.revision = {1};
  original.cfg_revision = {1};
  original.origins.push_back({{}, {12}});
  original.ops.push_back({.operation = analysis::ValueObjectAllocation{abc::PoolIndex{1}}});
  ObjectDescriptorPlan plan;
  plan.revision = original.revision;
  plan.cfg_revision = original.cfg_revision;
  plan.buffers.push_back({{}, ObjectBuffer{}});

  auto residual = original;
  ++residual.revision.value;
  ++residual.cfg_revision.value;
  test::Check(plan.MatchesConstants(original) && !plan.MatchesConstants(residual));

  auto& op = residual.ops.front();
  auto& buffer = std::get<analysis::ValueObjectAllocation>(op.operation);
  buffer.literal = abc::PoolIndex{2};
  test::Check(!plan.BindResidualConstants(original, residual));
  buffer.literal = abc::PoolIndex{1};
  op.life = analysis::ValueLife::kRemoved;
  test::Check(!plan.BindResidualConstants(original, residual));
  op.life = analysis::ValueLife::kLive;
  ++residual.origins.front().pc.value;
  test::Check(!plan.BindResidualConstants(original, residual));
  --residual.origins.front().pc.value;

  test::Check(plan.BindResidualConstants(original, residual));
  test::Check(plan.MatchesConstants(residual) && plan.revision == original.revision);
  ++residual.cfg_revision.value;
  test::Check(!plan.MatchesConstants(residual));
}
void CheckStagedDescriptorKeys() {
  const std::array<std::u16string, 3> names{u"retained", u"replaced", u"accessor"};
  const std::array<ExpressionConstant, 4> operations{
      AggregateConstant{0, 3}, NameId{0}, NameId{1}, NameId{2}};
  const auto null = TreeLiteral{NullLiteral{}};
  const std::array<ConstantProperty, 3> properties{
      ConstantProperty{{0}, null}, ConstantProperty{{1}, null},
      ConstantProperty{{2}, BufferedAccessorConstant{}}};
  const auto getter = AccessorDefinition{analysis::OpId{4}, {}};
  const std::array<ObjectDescriptorUpdate, 5> updates{
      ObjectDescriptorUpdate{{0}, names[0], BufferPropertyIndex{0}, BufferPropertyIndex{0}},
      ObjectDescriptorUpdate{{0}, names[1], BufferPropertyIndex{1}, BufferPropertyIndex{1}},
      ObjectDescriptorUpdate{{0}, names[2], BufferPropertyIndex{2}, AccessorDefinition{}},
      ObjectDescriptorUpdate{{0}, names[1], DefinitionOrder{1}, getter},
      ObjectDescriptorUpdate{{0}, names[2], DefinitionOrder{2}, Getter(5)}};
  ObjectDescriptorPlan descriptor{};
  descriptor.state = std::get<ObjectDescriptorState>(FoldObjectDescriptors(updates));
  ExpressionConstants constants{.operations = operations, .name_count = names.size(),
                                .properties = properties, .object_descriptors = &descriptor};
  LiteralPlan staged;
  staged.objects.push_back({{0}, 0, 1, LiteralForm::kStatements});
  staged.definitions.push_back({1});
  const auto check = [&] {
    return CheckStagedLiteralNames(staged, {}, constants, names,
        [](std::uint64_t) {}, [](std::size_t, std::size_t) {});
  };
  test::Check(check());
  staged.definitions[0] = {2};
  test::Check(!check());  // A previous data slot now denotes an accessor.
  staged.definitions[0] = {3};
  test::Check(!check());  // An accessor seed never denotes a writable data slot.
  staged.definitions[0] = {1};
  constants.object_descriptors = nullptr;
  test::Check(!check());
}
void Cases() {
  std::vector<ObjectDescriptorUpdate> updates{
      {{1}, u"value", BufferPropertyIndex{0}, AccessorDefinition{}},
      {{1}, u"tail", BufferPropertyIndex{1}, BufferPropertyIndex{1}},
      {{1}, u"value", DefinitionOrder{10}, Getter(20)},
      {{1}, u"value", DefinitionOrder{11}, Setter(21)},
      {{1}, u"value", DefinitionOrder{12}, Getter(22)},
      {{1}, u"added", DefinitionOrder{13}, Setter(23)},
      {{2}, u"value", DefinitionOrder{14}, Getter(24)}};
  const std::u16string same_key = u"value";
  updates[4].key = same_key;  // Equal spelling from distinct constant storage.
  auto result = Fold(updates);
  test::Check(result.properties.size() == 4);
  test::Check(result.properties[0].key == u"value" &&
              result.properties[1].key == u"tail" &&
              result.properties[2].key == u"added");
  const std::vector<ObjectDescriptorEvent> events{
      {{0}, BufferPropertyIndex{0}, AccessorDefinition{}},
      {{1}, BufferPropertyIndex{1}, BufferPropertyIndex{1}},
      {{0}, DefinitionOrder{10}, Getter(20)},
      {{0}, DefinitionOrder{11}, Setter(21)},
      {{0}, DefinitionOrder{12}, Getter(22)},
      {{2}, DefinitionOrder{13}, Setter(23)},
      {{3}, DefinitionOrder{14}, Getter(24)}};
  test::Check(result.events ==
              events);  // Getter 20 survives as an event, not as final state.
  const auto merged = std::get<AccessorDefinition>(result.properties[0].value);
  test::Check(merged.getter == analysis::OpId{22} &&
              merged.setter == analysis::OpId{21});
  test::Check(!std::get<AccessorDefinition>(result.properties[2].value).getter);
  test::Check(std::get<AccessorDefinition>(result.properties[3].value).getter ==
              analysis::OpId{24});
  std::reverse(updates.begin(), updates.end());
  result = Fold(updates);
  test::Check(result.events == events);
  test::Check(std::get<AccessorDefinition>(result.properties[0].value) ==
              merged);
  updates.push_back(
      {{1}, u"value", DefinitionOrder{15}, MethodDefinition{{25}}});
  test::Check(
      std::get<MethodDefinition>(Fold(updates).properties[0].value).method ==
      analysis::OpId{25});
  updates.push_back({{1}, u"value", DefinitionOrder{16}, Setter(26)});
  const auto reset =
      std::get<AccessorDefinition>(Fold(updates).properties[0].value);
  test::Check(!reset.getter && reset.setter == analysis::OpId{26});
  updates.push_back(
      {{1}, u"value", DefinitionOrder{17}, BufferPropertyIndex{1}});
  test::Check(
      std::get<BufferPropertyIndex>(Fold(updates).properties[0].value).value ==
      1);
  auto invalid = updates;
  invalid.push_back({{1}, u"other", DefinitionOrder{17}, Getter(30)});
  test::Check(std::get<ObjectDescriptorError>(FoldObjectDescriptors(invalid)) ==
              ObjectDescriptorError::kOrder);
  invalid = updates;
  invalid.push_back(updates.back());
  test::Check(std::get<ObjectDescriptorError>(FoldObjectDescriptors(invalid)) ==
              ObjectDescriptorError::kOrder);
  invalid = updates;
  invalid.push_back({{1}, u"empty", DefinitionOrder{18}, AccessorDefinition{}});
  test::Check(std::get<ObjectDescriptorError>(FoldObjectDescriptors(invalid)) ==
              ObjectDescriptorError::kInput);
  std::array<ObjectDescriptorUpdate, 1> empty{
      {{{1}, u"empty", BufferPropertyIndex{0}, AccessorDefinition{}}}};
  test::Check(
      !std::get<AccessorDefinition>(Fold(empty).properties[0].value).getter);
}
std::uint64_t Scale(std::uint32_t count) {
  std::vector<std::u16string> names;
  names.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto decimal = std::to_string(i);
    names.emplace_back(decimal.begin(), decimal.end());
  }
  std::vector<ObjectDescriptorUpdate> updates;
  for (std::uint32_t i = 0; i < count; ++i) {
    updates.push_back(
        {{1}, names[i], BufferPropertyIndex{i}, AccessorDefinition{}});
    updates.push_back({{1}, names[i], DefinitionOrder{3 * i}, Getter(3 * i)});
    updates.push_back(
        {{1}, names[i], DefinitionOrder{3 * i + 1}, Setter(3 * i + 1)});
    updates.push_back(
        {{1}, names[i], DefinitionOrder{3 * i + 2}, Getter(3 * i + 2)});
  }
  std::reverse(updates.begin(), updates.end());
  auto result = Fold(updates);
  test::Check(result.properties.size() == count);
  test::Check(result.events.size() == updates.size());
  for (std::uint32_t i = 0; i < count; ++i) {
    test::Check(result.properties[i].key == names[i]);
    test::Check(result.events[i] ==
                ObjectDescriptorEvent{
                    {i}, BufferPropertyIndex{i}, AccessorDefinition{}});
    const auto start = count + 3 * i;
    test::Check(
        result.events[start] ==
        ObjectDescriptorEvent{{i}, DefinitionOrder{3 * i}, Getter(3 * i)});
    test::Check(result.events[start + 1] ==
                ObjectDescriptorEvent{
                    {i}, DefinitionOrder{3 * i + 1}, Setter(3 * i + 1)});
    test::Check(result.events[start + 2] ==
                ObjectDescriptorEvent{
                    {i}, DefinitionOrder{3 * i + 2}, Getter(3 * i + 2)});
    const auto& value =
        std::get<AccessorDefinition>(result.properties[i].value);
    test::Check(value.getter == analysis::OpId{3 * i + 2} &&
                value.setter == analysis::OpId{3 * i + 1});
  }
  analysis::SemanticBudget exact{result.allocated_bytes, result.work};
  test::Check(std::holds_alternative<ObjectDescriptorState>(
      FoldObjectDescriptors(updates, exact)));
  --exact.work;
  test::Check(std::get<ObjectDescriptorError>(FoldObjectDescriptors(
                  updates, exact)) == ObjectDescriptorError::kWorkLimit);
  ++exact.work;
  --exact.bytes;
  test::Check(std::get<ObjectDescriptorError>(FoldObjectDescriptors(
                  updates, exact)) == ObjectDescriptorError::kResourceLimit);
  std::cout << "properties=" << count << " work=" << result.work << '\n';
  return result.work;
}
}  // namespace
int main() {
  Cases();
  CheckResidualBufferIdentity();
  CheckStagedDescriptorKeys();
  const auto empty = Fold({});
  test::Check(empty.properties.empty() && empty.events.empty());
  std::uint64_t previous = 0;
  for (auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto work = Scale(count);
    if (count > 200) test::Check(work < 3 * previous);
    previous = work;
  }
}
