// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_DESCRIPTORS_H_
#define ABCD_SOURCE_OBJECT_DESCRIPTORS_H_
#include <string>
#include <string_view>

#include "member_definitions.h"
namespace abcd::source {
struct BufferPropertyIndex {
  std::uint32_t value;
  auto operator<=>(const BufferPropertyIndex&) const = default;
};
struct ObjectDataWrite {
  analysis::OpId operation;
  std::optional<ComputedMemberKey> computed = {};
  bool operator==(const ObjectDataWrite&) const = default;
};
struct ObjectMutationDefinition {
  analysis::OpId operation;
  analysis::ObjectMutationKind kind;
  bool operator==(const ObjectMutationDefinition&) const = default;
};
struct ComputedObjectMethod {
  ComputedMemberKey key;
  decltype(MemberDefinitionSite::members) members;
  bool operator==(const ComputedObjectMethod&) const = default;
};
using ObjectDescriptorValue =
    std::variant<BufferPropertyIndex, MethodDefinition, AccessorDefinition, ObjectDataWrite,
                 ComputedObjectMethod, ObjectMutationDefinition>;
// Each occurrence requires its own ordered event. A prototype setter does
// not define an own key, even if the object also defines "__proto__".
[[nodiscard]] inline bool IsUnkeyedObjectDefinition(const ObjectDescriptorValue& value) {
  if (const auto* data = std::get_if<ObjectDataWrite>(&value)) return data->computed.has_value();
  return std::holds_alternative<ComputedObjectMethod>(value) ||
      std::holds_alternative<ObjectMutationDefinition>(value);
}
using ObjectDefinitionPosition =
    std::variant<BufferPropertyIndex, DefinitionOrder>;
struct ObjectDescriptorUpdate {
  analysis::OpId allocation;
  std::u16string_view key;
  // Buffer ordinals precede all installation positions. Installation positions
  // come from the independently proved effect order, never numeric OpId order.
  ObjectDefinitionPosition position;
  ObjectDescriptorValue value;
};
struct ObjectDescriptor {
  analysis::OpId allocation;
  std::u16string key;
  // Computed methods, spreads and prototype setters keep individual
  // occurrences here. Their key field is empty.
  ObjectDefinitionPosition first;
  ObjectDescriptorValue value;
};
struct ObjectDescriptorId {
  std::uint32_t value;
  auto operator<=>(const ObjectDescriptorId&) const = default;
};
struct ObjectDescriptorEvent {
  ObjectDescriptorId property;
  ObjectDefinitionPosition position;
  ObjectDescriptorValue value;
  bool operator==(const ObjectDescriptorEvent&) const = default;
};
struct ObjectDescriptorState {
  // Allocation then first-definition order; replacing a component never moves
  // the property's slot. Integer-key enumeration is left to native objects.
  std::vector<ObjectDescriptor> properties;
  // Original buffer/update events in allocation/position order, including
  // overwritten methods. IDs index properties after insertion-order sorting.
  // Final descriptor equality alone cannot discharge these source occurrences.
  std::vector<ObjectDescriptorEvent> events;
};
enum class ObjectDescriptorError : std::uint8_t {
  kInput,
  kOrder,
  kResourceLimit,
  kWorkLimit
};
// Pure descriptor reduction, NOT a recovery proof. The caller must establish
// buffer/key identity, complete updates and their execution order, private
// construction and source correspondence. Empty accessor components remain
// absent, not fabricated function bodies. Pinned DefineGetterSetterByValue
// updates only provided components; a data definition resets both components.
// O(N log N * key-comparison cost), O(N + retained key bytes) memory, bounded.
[[nodiscard]] std::variant<ObjectDescriptorState, ObjectDescriptorError>
    FoldObjectDescriptors(std::span<const ObjectDescriptorUpdate>);
}  // namespace abcd::source
#endif
