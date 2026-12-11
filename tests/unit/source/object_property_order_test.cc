// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/object_property_order.h"

#include <algorithm>
#include <iostream>

#include "analysis/ssa_fixture.h"
using namespace abcd;
using namespace abcd::source;
namespace {
AccessorDefinition Getter(unsigned id) { return {analysis::OpId{id}, {}}; }
AccessorDefinition Setter(unsigned id) { return {{}, analysis::OpId{id}}; }
ObjectDescriptorState Fold(std::span<const ObjectDescriptorUpdate> updates) {
  return std::get<ObjectDescriptorState>(FoldObjectDescriptors(updates));
}
void Cases() {
  const std::vector<ObjectDescriptorUpdate> updates{
      {{1}, u"a", BufferPropertyIndex{0}, AccessorDefinition{}},
      {{1}, u"b", BufferPropertyIndex{1}, AccessorDefinition{}},
      {{1}, u"tail", BufferPropertyIndex{2}, BufferPropertyIndex{2}},
      {{1}, u"b", DefinitionOrder{0}, Getter(10)},
      {{1}, u"a", DefinitionOrder{1}, Setter(11)},
      {{1}, u"a", DefinitionOrder{2}, Getter(12)},
      {{1}, u"b", DefinitionOrder{3}, Setter(13)},
      {{1}, u"a", DefinitionOrder{4}, Getter(14)},
      {{2}, u"a", DefinitionOrder{0}, MethodDefinition{{20}}}};
  auto state = Fold(updates);
  auto order = std::get<ObjectPropertyOrder>(OrderObjectProperties(state));
  const std::vector<ObjectDescriptorEventId> expected{{4}, {3}, {2}, {5},
                                                      {6}, {7}, {8}};
  test::Check(order.events == expected);
  const auto verify = [&](auto events) {
    return VerifyObjectPropertyOrder(state, events);
  };
  test::Check(
      std::holds_alternative<ObjectPropertyOrderCheck>(verify(order.events)));
  auto changed = order.events;
  changed.erase(changed.begin() +
                3);  // Overwritten getter still has an occurrence.
  test::Check(std::holds_alternative<ObjectDescriptorError>(verify(changed)));
  changed = order.events;
  changed[3] = changed[5];
  test::Check(std::holds_alternative<ObjectDescriptorError>(verify(changed)));
  changed = order.events;
  std::swap(changed[0], changed[1]);  // First-key order.
  test::Check(std::holds_alternative<ObjectDescriptorError>(verify(changed)));
  changed = order.events;
  std::swap(changed[3], changed[5]);  // Same-key update order.
  test::Check(std::holds_alternative<ObjectDescriptorError>(verify(changed)));
  changed = order.events;
  std::swap(changed[3], changed[4]);  // Independent keys.
  test::Check(
      std::holds_alternative<ObjectPropertyOrderCheck>(verify(changed)));
  changed = order.events;
  std::swap(changed[5], changed[6]);  // Different allocations.
  test::Check(std::holds_alternative<ObjectDescriptorError>(verify(changed)));
  changed = order.events;
  changed[0] = {0};  // Empty seed cannot be a source RHS.
  test::Check(std::holds_alternative<ObjectDescriptorError>(verify(changed)));
  auto damaged = state;
  damaged.properties[0].value = Getter(99);
  test::Check(std::holds_alternative<ObjectDescriptorError>(
      OrderObjectProperties(damaged)));
  damaged = state;
  std::reverse(damaged.events.begin(), damaged.events.end());
  test::Check(std::holds_alternative<ObjectDescriptorError>(
      OrderObjectProperties(damaged)));
  const std::array<ObjectDescriptorUpdate, 1> unresolved{
      {{{1}, u"x", BufferPropertyIndex{0}, AccessorDefinition{}}}};
  test::Check(std::holds_alternative<ObjectDescriptorError>(
      OrderObjectProperties(Fold(unresolved))));
  // A later empty seed resets a data descriptor. Dropping that reset cannot
  // be justified by occurrence conservation, so final-descriptor replay fails.
  const std::array<ObjectDescriptorUpdate, 2> reset{
      {{{1}, u"x", BufferPropertyIndex{0}, BufferPropertyIndex{0}},
       {{1}, u"x", BufferPropertyIndex{1}, AccessorDefinition{}}}};
  test::Check(std::holds_alternative<ObjectDescriptorError>(
      OrderObjectProperties(Fold(reset))));
  const std::array<ObjectDescriptorUpdate, 3> recovered{
      {reset[0], reset[1], {{1}, u"x", DefinitionOrder{0}, Setter(7)}}};
  test::Check(std::holds_alternative<ObjectPropertyOrder>(
      OrderObjectProperties(Fold(recovered))));
  test::Check(
      std::get<ObjectPropertyOrder>(OrderObjectProperties({})).events.empty());

  const std::array<ObjectDescriptorUpdate, 4> mixed{{
      {{1}, u"data", BufferPropertyIndex{0}, BufferPropertyIndex{0}},
      {{1}, u"accessor", BufferPropertyIndex{1}, AccessorDefinition{}},
      {{1}, u"data", DefinitionOrder{0}, ObjectDataWrite{{21}}},
      {{1}, u"accessor", DefinitionOrder{1}, Getter(22)}}};
  const auto mixed_state = Fold(mixed);
  const auto mixed_order = std::get<ObjectPropertyOrder>(OrderObjectProperties(mixed_state));
  test::Check(mixed_order.events == std::vector<ObjectDescriptorEventId>{{0}, {2}, {3}});
  test::Check(std::get<ObjectDataWrite>(mixed_state.properties.front().value).operation == analysis::OpId{21});
}
void UnkeyedDefinitionOrder() {
  const std::array<ObjectDescriptorUpdate, 7> updates{{
      {{1}, u"x", BufferPropertyIndex{0}, BufferPropertyIndex{0}},
      {{1}, u"", BufferPropertyIndex{1}, BufferPropertyIndex{1}},
      {{1}, {}, DefinitionOrder{0}, ComputedObjectMethod{{{1}}, {{30}}}},
      {{1}, u"x", DefinitionOrder{1}, Setter(20)},
      {{1}, {}, DefinitionOrder{2}, ComputedObjectMethod{{{2}}, {{31}}}},
      {{1}, u"", DefinitionOrder{3}, Getter(21)},
      {{2}, u"x", DefinitionOrder{0}, MethodDefinition{{32}}}}};
  const auto state = Fold(updates);
  const auto order = std::get<ObjectPropertyOrder>(OrderObjectProperties(state));
  test::Check(order.events == std::vector<ObjectDescriptorEventId>{{0}, {1}, {2}, {3}, {4}, {5}, {6}});
  test::Check(state.properties.size() == 5);
  test::Check(state.events[1].property != state.events[2].property &&
      state.events[2].property != state.events[4].property);
  auto moved = order.events;
  // The two occurrences could select the same runtime key, including the
  // empty string. A per-static-key check would accept these swaps.
  std::swap(moved[2], moved[3]);
  test::Check(std::holds_alternative<ObjectDescriptorError>(VerifyObjectPropertyOrder(state, moved)));
  moved = order.events;
  std::swap(moved[4], moved[5]);
  test::Check(std::holds_alternative<ObjectDescriptorError>(VerifyObjectPropertyOrder(state, moved)));

  const std::array<ObjectDescriptorUpdate, 4> spreads{{
      {{1}, u"", BufferPropertyIndex{0}, BufferPropertyIndex{0}},
      {{1}, {}, DefinitionOrder{0}, ObjectMutationDefinition{{10}, analysis::ObjectMutationKind::kCopyProperties}},
      {{1}, u"m", DefinitionOrder{1}, MethodDefinition{{11}}},
      {{1}, {}, DefinitionOrder{2}, ObjectMutationDefinition{{12}, analysis::ObjectMutationKind::kCopyProperties}}}};
  const auto spread_state = Fold(spreads);
  const auto spread_order = std::get<ObjectPropertyOrder>(OrderObjectProperties(spread_state));
  test::Check(spread_order.events == std::vector<ObjectDescriptorEventId>{{0}, {1}, {2}, {3}});
  test::Check(spread_state.properties.size() == spreads.size());
  moved = spread_order.events;
  std::swap(moved[1], moved[2]);
  test::Check(std::holds_alternative<ObjectDescriptorError>(VerifyObjectPropertyOrder(spread_state, moved)));
  moved = spread_order.events;
  std::swap(moved[2], moved[3]);
  test::Check(std::holds_alternative<ObjectDescriptorError>(VerifyObjectPropertyOrder(spread_state, moved)));

  const std::array<ObjectDescriptorUpdate, 4> prototype{{
      {{1}, u"__proto__", BufferPropertyIndex{0}, BufferPropertyIndex{0}},
      {{1}, u"", DefinitionOrder{0}, ObjectDataWrite{{40}}},
      {{1}, {}, DefinitionOrder{1}, ObjectMutationDefinition{{41}, analysis::ObjectMutationKind::kSetPrototype}},
      {{1}, u"__proto__", DefinitionOrder{2}, Getter(42)}}};
  const auto proto_state = Fold(prototype);
  test::Check(proto_state.properties.size() == 3);
  test::Check(proto_state.events[0].property == proto_state.events[3].property);
  test::Check(proto_state.events[1].property != proto_state.events[2].property);
  const auto proto_order = std::get<ObjectPropertyOrder>(OrderObjectProperties(proto_state));
  test::Check(proto_order.events == std::vector<ObjectDescriptorEventId>{{0}, {1}, {2}, {3}});
  moved = proto_order.events;
  std::swap(moved[2], moved[3]);
  test::Check(std::holds_alternative<ObjectDescriptorError>(VerifyObjectPropertyOrder(proto_state, moved)));
}
std::uint64_t Scale(unsigned n, bool mixed) {
  std::vector<std::u16string> names;
  names.reserve(n);
  for (unsigned i = 0; i < n; ++i) {
    auto text = std::to_string(i);
    names.emplace_back(text.begin(), text.end());
  }
  std::vector<ObjectDescriptorUpdate> updates;
  for (unsigned i = 0; i < n; ++i) {
    updates.push_back(
        {{1}, names[i], BufferPropertyIndex{i}, AccessorDefinition{}});
    const auto first = mixed ? ObjectDescriptorValue{ObjectDataWrite{{3 * i}}} :
        ObjectDescriptorValue{Getter(3 * i)};
    updates.push_back({{1}, names[i], DefinitionOrder{3 * i}, first});
    updates.push_back(
        {{1}, names[i], DefinitionOrder{3 * i + 1}, Setter(3 * i + 1)});
    updates.push_back(
        {{1}, names[i], DefinitionOrder{3 * i + 2}, Getter(3 * i + 2)});
  }
  auto state = Fold(updates);
  auto order = std::get<ObjectPropertyOrder>(OrderObjectProperties(state));
  test::Check(order.events.size() == 3 * n);
  analysis::SemanticBudget exact{order.allocated_bytes, order.work};
  test::Check(std::holds_alternative<ObjectPropertyOrder>(
      OrderObjectProperties(state, exact)));
  --exact.work;
  test::Check(std::get<ObjectDescriptorError>(OrderObjectProperties(
                  state, exact)) == ObjectDescriptorError::kWorkLimit);
  ++exact.work;
  --exact.bytes;
  test::Check(std::get<ObjectDescriptorError>(OrderObjectProperties(
                  state, exact)) == ObjectDescriptorError::kResourceLimit);
  auto check = std::get<ObjectPropertyOrderCheck>(
      VerifyObjectPropertyOrder(state, order.events));
  exact = {check.allocated_bytes, check.work};
  test::Check(std::holds_alternative<ObjectPropertyOrderCheck>(
      VerifyObjectPropertyOrder(state, order.events, exact)));
  --exact.work;
  test::Check(std::get<ObjectDescriptorError>(
                  VerifyObjectPropertyOrder(state, order.events, exact)) ==
              ObjectDescriptorError::kWorkLimit);
  std::cout << n << " work=" << order.work << '\n';
  return order.work;
}
}  // namespace
int main() {
  Cases();
  UnkeyedDefinitionOrder();
  for (const bool mixed : {false, true}) {
    const auto a = Scale(200, mixed);
    Scale(201, mixed);
    const auto b = Scale(400, mixed), c = Scale(800, mixed);
    test::Check(b < 3 * a && c < 3 * b);
  }
}
