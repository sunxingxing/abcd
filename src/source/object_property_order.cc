// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_property_order.h"

#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
using Error = ObjectDescriptorError;
bool Empty(const ObjectDescriptorEvent& event) {
  const auto* accessor = std::get_if<AccessorDefinition>(&event.value);
  return accessor && !accessor->getter && !accessor->setter;
}
void Apply(std::optional<ObjectDescriptorValue>& current,
           const ObjectDescriptorValue& value) {
  if (const auto* update = std::get_if<AccessorDefinition>(&value)) {
    if (!current || !std::holds_alternative<AccessorDefinition>(*current))
      current = AccessorDefinition{};
    auto& accessor = std::get<AccessorDefinition>(*current);
    if (update->getter) accessor.getter = update->getter;
    if (update->setter) accessor.setter = update->setter;
  } else
    current = value;
}
class Budget {
 public:
  explicit Budget(analysis::SemanticBudget limit)
      : left(limit) {}
  void Step(std::uint64_t n = 1) {
    if (n > left.work) throw Error::kWorkLimit;
    left.work -= n;
  }
  void Admit(std::size_t n, std::size_t width) {
    if (n > left.bytes / width) throw Error::kResourceLimit;
    left.bytes -= n * width;
  }
  template <class T>
  void Size(std::vector<T>& values, std::size_t n) {
    Admit(n, sizeof(T));
    values.resize(n);
    Admit(values.capacity() - n, sizeof(T));
  }
  analysis::SemanticBudget left;
};
void Require(bool ok) {
  if (!ok) throw Error::kInput;
}
auto Position(const ObjectDefinitionPosition& position) {
  return std::pair(
      position.index(),
      std::visit([](auto value) { return value.value; }, position));
}
}  // namespace
std::variant<ObjectPropertyOrderCheck, ObjectDescriptorError>
VerifyObjectPropertyOrder(const ObjectDescriptorState& state,
                          std::span<const ObjectDescriptorEventId> order,
                          analysis::SemanticBudget limit) {
  try {
    Budget budget(limit);
    struct Property {
      std::optional<ObjectDescriptorValue> original, source;
      std::optional<std::uint32_t> last;
      bool emitted = false;
    };
    std::vector<Property> properties;
    budget.Size(properties, state.properties.size());
    std::vector<bool> seen;
    budget.Size(seen, state.events.size());
    std::size_t next_original = 0, next_source = 0, concrete = 0;
    bool has_unkeyed_definition = false;
    for (std::size_t i = 0; i < state.events.size(); ++i) {
      budget.Step();
      const auto& event = state.events[i];
      Require(event.property.value < properties.size());
      const auto& descriptor = state.properties[event.property.value];
      auto& property = properties[event.property.value];
      if (i) {
        const auto& before = state.events[i - 1];
        const auto& previous = state.properties[before.property.value];
        Require(previous.allocation < descriptor.allocation ||
                (previous.allocation == descriptor.allocation &&
                 Position(before.position) < Position(event.position)));
      }
      if (!property.original) {
        Require(event.property.value == next_original++ &&
                descriptor.first == event.position);
      }
      Require(!Empty(event) ||
              std::holds_alternative<BufferPropertyIndex>(event.position));
      Apply(property.original, event.value);
      has_unkeyed_definition |= IsUnkeyedObjectDefinition(event.value);
      if (!Empty(event)) ++concrete;
    }
    Require(next_original == properties.size() && concrete == order.size());
    std::optional<analysis::OpId> allocation;
    std::size_t original_end = 0;
    bool exact_order = false;
    std::optional<ObjectDescriptorEventId> previous;
    for (const auto id : order) {
      budget.Step();
      Require(id.value < state.events.size() && !seen[id.value]);
      seen[id.value] = true;
      const auto& event = state.events[id.value];
      Require(!Empty(event));
      const auto current = state.properties[event.property.value].allocation;
      Require(!allocation || *allocation <= current);
      if (has_unkeyed_definition && allocation != current) {
        exact_order = false;
        previous.reset();
        for (; original_end < state.events.size(); ++original_end) {
          budget.Step();
          const auto& original = state.events[original_end];
          if (state.properties[original.property.value].allocation != current) break;
          exact_order |= IsUnkeyedObjectDefinition(original.value);
        }
      }
      // A spread or computed key can overwrite earlier properties. Prototype
      // operand effects must also stay in order with every installation,
      // including repeated definitions of known keys.
      if (exact_order) {
        Require(!previous || *previous < id);
        previous = id;
      }
      allocation = current;
      auto& property = properties[event.property.value];
      Require(!property.last || *property.last < id.value);
      property.last = id.value;
      if (!property.emitted) {
        Require(event.property.value == next_source++);
        property.emitted = true;
      }
      Apply(property.source, event.value);
    }
    Require(next_source == properties.size());
    for (std::size_t i = 0; i < properties.size(); ++i) {
      budget.Step();
      const auto& property = properties[i];
      Require(property.original && property.source &&
              *property.original == state.properties[i].value &&
              *property.source == *property.original);
    }
    return ObjectPropertyOrderCheck{limit.bytes - budget.left.bytes,
                                    limit.work - budget.left.work};
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
std::variant<ObjectPropertyOrder, ObjectDescriptorError> OrderObjectProperties(
    const ObjectDescriptorState& state, analysis::SemanticBudget limit) {
  try {
    Budget budget(limit);
    Require(state.events.size() <= std::numeric_limits<std::uint32_t>::max());
    std::vector<std::optional<ObjectDescriptorEventId>> first;
    budget.Size(first, state.properties.size());
    bool mixed = false;
    for (std::size_t i = 0; i < state.events.size(); ++i) {
      budget.Step();
      const auto& event = state.events[i];
      Require(event.property.value < first.size());
      mixed |= std::holds_alternative<ObjectDataWrite>(event.value) ||
          IsUnkeyedObjectDefinition(event.value);
      if (!Empty(event) && !first[event.property.value])
        first[event.property.value] =
            ObjectDescriptorEventId{static_cast<std::uint32_t>(i)};
    }
    ObjectPropertyOrder result;
    budget.Admit(state.events.size(), sizeof(ObjectDescriptorEventId));
    result.events.reserve(state.events.size());
    budget.Admit(result.events.capacity() - state.events.size(),
                 sizeof(ObjectDescriptorEventId));
    std::vector<bool> emitted;
    budget.Size(emitted, state.events.size());
    auto end = state.events.size();
    for (std::size_t begin = 0; begin < state.events.size(); begin = end) {
      bool keep_concrete_order = false;
      if (mixed) {
        const auto allocation = state.properties[state.events[begin].property.value].allocation;
        bool has_data = false, has_unkeyed_definition = false, ordered_slots = true;
        std::optional<ObjectDescriptorId> last_slot;
        end = begin;
        for (; end < state.events.size(); ++end) {
          budget.Step();
          const auto& event = state.events[end];
          if (state.properties[event.property.value].allocation != allocation) break;
          has_data |= std::holds_alternative<ObjectDataWrite>(event.value);
          has_unkeyed_definition |= IsUnkeyedObjectDefinition(event.value);
          if (first[event.property.value] == ObjectDescriptorEventId{static_cast<std::uint32_t>(end)}) {
            ordered_slots &= !last_slot || *last_slot < event.property;
            last_slot = event.property;
          }
        }
        // If all concrete entries establish the same key order, an empty
        // accessor seed does not require advancing its real installation.
        keep_concrete_order = has_unkeyed_definition || (has_data && ordered_slots);
      }
      for (std::size_t i = begin; i < end; ++i) {
        budget.Step();
        const auto& event = state.events[i];
        const auto& candidate = first[event.property.value];
        Require(candidate.has_value());
        if (keep_concrete_order && Empty(event)) continue;
        const auto id = Empty(event) ? *candidate : ObjectDescriptorEventId{static_cast<std::uint32_t>(i)};
        if (!emitted[id.value]) {
          emitted[id.value] = true;
          result.events.push_back(id);
        }
      }
    }
    // The verifier's scratch is bounded by the remaining allowance. Charge it
    // conservatively as retained scratch too; no hidden per-property graph
    // walk.
    auto checked = VerifyObjectPropertyOrder(state, result.events, budget.left);
    if (const auto* error = std::get_if<Error>(&checked)) return *error;
    const auto& check = std::get<ObjectPropertyOrderCheck>(checked);
    budget.Admit(check.allocated_bytes, 1);
    budget.Step(check.work);
    result.allocated_bytes = limit.bytes - budget.left.bytes;
    result.work = limit.work - budget.left.work;
    return result;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source
