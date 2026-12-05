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
  bool operator==(const ObjectDataWrite&) const = default;
};
struct ObjectSpreadDefinition {
  analysis::OpId operation;
  bool operator==(const ObjectSpreadDefinition&) const = default;
};
struct ComputedObjectMethod {
  ComputedMemberKey key;
  MethodDefinition method;
  bool operator==(const ComputedObjectMethod&) const = default;
};
using ObjectDescriptorValue =
    std::variant<BufferPropertyIndex, MethodDefinition, AccessorDefinition, ObjectDataWrite,
                 ComputedObjectMethod, ObjectSpreadDefinition>;
[[nodiscard]] inline bool HasUnresolvedObjectKeys(const ObjectDescriptorValue& value) {
  return std::holds_alternative<ComputedObjectMethod>(value) ||
      std::holds_alternative<ObjectSpreadDefinition>(value);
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
  // Computed methods and spreads keep their occurrences here. Their runtime
  // keys may collide with any other occurrence in this object.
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
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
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
    FoldObjectDescriptors(std::span<const ObjectDescriptorUpdate>,
                          analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif
