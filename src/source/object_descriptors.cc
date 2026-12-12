// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_descriptors.h"

#include <algorithm>
#include <limits>
#include <new>
#include <numeric>
#include <stdexcept>
#include <tuple>
namespace abcd::source {
namespace {
auto Position(const ObjectDefinitionPosition& position) {
  return std::pair{
      position.index(),
      std::visit([](auto value) { return value.value; }, position)};
}
}  // namespace
std::variant<ObjectDescriptorState, ObjectDescriptorError>
FoldObjectDescriptors(std::span<const ObjectDescriptorUpdate> updates) {
  using Error = ObjectDescriptorError;
  try {
    std::vector<std::size_t> order;
    order.resize(updates.size());
    std::iota(order.begin(), order.end(), 0);
    for (const auto& update : updates) {
      const auto* accessor = std::get_if<AccessorDefinition>(&update.value);
      if (std::holds_alternative<DefinitionOrder>(update.position) &&
          accessor && !accessor->getter && !accessor->setter)
        throw Error::kInput;
      if (IsUnkeyedObjectDefinition(update.value) &&
          (!update.key.empty() || !std::holds_alternative<DefinitionOrder>(update.position)))
        throw Error::kInput;
    }
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      return std::tuple(updates[a].allocation, Position(updates[a].position)) <
             std::tuple(updates[b].allocation, Position(updates[b].position));
    });
    for (std::size_t i = 1; i < order.size(); ++i) {
      const auto& a = updates[order[i - 1]];
      const auto& b = updates[order[i]];
      if (a.allocation == b.allocation &&
          Position(a.position) == Position(b.position))
        throw Error::kOrder;
    }
    const auto keys = [&](std::u16string_view a, std::u16string_view b) {
      return a.compare(b);
    };
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      const auto& left = updates[a];
      const auto& right = updates[b];
      if (left.allocation != right.allocation)
        return left.allocation < right.allocation;
      const bool left_unkeyed = IsUnkeyedObjectDefinition(left.value);
      const bool right_unkeyed = IsUnkeyedObjectDefinition(right.value);
      if (left_unkeyed != right_unkeyed) return !left_unkeyed;
      if (left_unkeyed) return Position(left.position) < Position(right.position);
      const auto key = keys(left.key, right.key);
      return key ? key < 0 : Position(left.position) < Position(right.position);
    });
    ObjectDescriptorState result;
    result.events.resize(updates.size());
    result.properties.reserve(updates.size());
    for (std::size_t begin = 0; begin < order.size();) {
      const auto& first = updates[order[begin]];
      auto value = first.value;
      auto end = begin + 1;
      const bool unkeyed = IsUnkeyedObjectDefinition(first.value);
      for (; !unkeyed && end < order.size(); ++end) {
        const auto& next = updates[order[end]];
        if (next.allocation != first.allocation || IsUnkeyedObjectDefinition(next.value) ||
            keys(next.key, first.key))
          break;
        if (const auto* update = std::get_if<AccessorDefinition>(&next.value)) {
          auto* accessor = std::get_if<AccessorDefinition>(&value);
          if (!accessor) {
            value = AccessorDefinition{};
            accessor = &std::get<AccessorDefinition>(value);
          }
          if (update->getter) accessor->getter = update->getter;
          if (update->setter) accessor->setter = update->setter;
        } else
          value = next.value;
      }
      if (result.properties.size() >= std::numeric_limits<std::uint32_t>::max())
        throw Error::kResourceLimit;
      const ObjectDescriptorId property{
          static_cast<std::uint32_t>(result.properties.size())};
      for (auto at = begin; at < end; ++at) {
        const auto index = order[at];
        const auto& update = updates[index];
        result.events[index] = {property, update.position, update.value};
      }
      if (first.key.size() == std::numeric_limits<std::size_t>::max())
        throw Error::kResourceLimit;
      std::u16string key(first.key);
      result.properties.push_back(
          {first.allocation, std::move(key), first.position, value});
      begin = end;
    }
    // Reuse the update-order arena to sort property IDs, then remap events in
    // one linear pass. No per-property scan of the event stream or key copies.
    order.resize(result.properties.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      const auto& left = result.properties[a];
      const auto& right = result.properties[b];
      return std::tuple(left.allocation, Position(left.first)) <
             std::tuple(right.allocation, Position(right.first));
    });
    std::vector<ObjectDescriptorId> remap;
    remap.resize(order.size());
    std::vector<ObjectDescriptor> properties;
    properties.reserve(order.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
      remap[order[i]] = {static_cast<std::uint32_t>(i)};
      properties.push_back(std::move(result.properties[order[i]]));
    }
    result.properties = std::move(properties);
    for (auto& event : result.events) {
      event.property = remap[event.property.value];
    }
    std::sort(
        result.events.begin(), result.events.end(),
        [&](const auto& a, const auto& b) {
          return std::tuple(result.properties[a.property.value].allocation,
                            Position(a.position)) <
                 std::tuple(result.properties[b.property.value].allocation,
                            Position(b.position));
        });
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
