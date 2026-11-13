#include "../../../src/source/object_descriptors.h"

#include <algorithm>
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
  const auto empty = Fold({});
  test::Check(empty.properties.empty() && empty.events.empty());
  std::uint64_t previous = 0;
  for (auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto work = Scale(count);
    if (count > 200) test::Check(work < 3 * previous);
    previous = work;
  }
}
