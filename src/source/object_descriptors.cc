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
FoldObjectDescriptors(std::span<const ObjectDescriptorUpdate> updates,
                      analysis::SemanticBudget budget) {
  using Error = ObjectDescriptorError;
  const auto initial = budget;
  try {
    const auto step = [&](std::uint64_t n = 1) {
      if (n > budget.work) throw Error::kWorkLimit;
      budget.work -= n;
    };
    const auto admit = [&](std::size_t n, std::size_t width) {
      if (n > budget.bytes / width) throw Error::kResourceLimit;
      budget.bytes -= n * width;
    };
    std::vector<std::size_t> order;
    admit(updates.size(), sizeof(std::size_t));
    order.resize(updates.size());
    admit(order.capacity() - order.size(), sizeof(std::size_t));
    step(order.size());
    std::iota(order.begin(), order.end(), 0);
    for (const auto& update : updates) {
      step();
      const auto* accessor = std::get_if<AccessorDefinition>(&update.value);
      if (std::holds_alternative<DefinitionOrder>(update.position) &&
          accessor && !accessor->getter && !accessor->setter)
        throw Error::kInput;
      if (std::holds_alternative<ComputedObjectMethod>(update.value) &&
          (!update.key.empty() || !std::holds_alternative<DefinitionOrder>(update.position)))
        throw Error::kInput;
    }
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      step();
      return std::tuple(updates[a].allocation, Position(updates[a].position)) <
             std::tuple(updates[b].allocation, Position(updates[b].position));
    });
    for (std::size_t i = 1; i < order.size(); ++i) {
      step();
      const auto& a = updates[order[i - 1]];
      const auto& b = updates[order[i]];
      if (a.allocation == b.allocation &&
          Position(a.position) == Position(b.position))
        throw Error::kOrder;
    }
    const auto keys = [&](std::u16string_view a, std::u16string_view b) {
      step(std::min(a.size(), b.size()));
      return a.compare(b);
    };
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      step();
      const auto& left = updates[a];
      const auto& right = updates[b];
      if (left.allocation != right.allocation)
        return left.allocation < right.allocation;
      const bool left_computed = std::holds_alternative<ComputedObjectMethod>(left.value);
      const bool right_computed = std::holds_alternative<ComputedObjectMethod>(right.value);
      if (left_computed != right_computed) return !left_computed;
      if (left_computed) return Position(left.position) < Position(right.position);
      const auto key = keys(left.key, right.key);
      return key ? key < 0 : Position(left.position) < Position(right.position);
    });
    ObjectDescriptorState result;
    admit(updates.size(), sizeof(ObjectDescriptorEvent));
    result.events.resize(updates.size());
    admit(result.events.capacity() - result.events.size(),
          sizeof(ObjectDescriptorEvent));
    admit(updates.size(), sizeof(ObjectDescriptor));
    result.properties.reserve(updates.size());
    admit(result.properties.capacity() - updates.size(),
          sizeof(ObjectDescriptor));
    for (std::size_t begin = 0; begin < order.size();) {
      step();
      const auto& first = updates[order[begin]];
      auto value = first.value;
      auto end = begin + 1;
      const bool computed = std::holds_alternative<ComputedObjectMethod>(first.value);
      for (; !computed && end < order.size(); ++end) {
        step();
        const auto& next = updates[order[end]];
        if (next.allocation != first.allocation || std::holds_alternative<ComputedObjectMethod>(next.value) ||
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
        step();
        const auto index = order[at];
        const auto& update = updates[index];
        result.events[index] = {property, update.position, update.value};
      }
      step(first.key.size());
      if (first.key.size() == std::numeric_limits<std::size_t>::max())
        throw Error::kResourceLimit;
      admit(first.key.size() + 1, sizeof(char16_t));
      std::u16string key(first.key);
      admit(key.capacity() - first.key.size(), sizeof(char16_t));
      result.properties.push_back(
          {first.allocation, std::move(key), first.position, value});
      begin = end;
    }
    // Reuse the update-order arena to sort property IDs, then remap events in
    // one linear pass. No per-property scan of the event stream or key copies.
    order.resize(result.properties.size());
    step(order.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      step();
      const auto& left = result.properties[a];
      const auto& right = result.properties[b];
      return std::tuple(left.allocation, Position(left.first)) <
             std::tuple(right.allocation, Position(right.first));
    });
    std::vector<ObjectDescriptorId> remap;
    admit(order.size(), sizeof(ObjectDescriptorId));
    remap.resize(order.size());
    admit(remap.capacity() - remap.size(), sizeof(ObjectDescriptorId));
    std::vector<ObjectDescriptor> properties;
    admit(order.size(), sizeof(ObjectDescriptor));
    properties.reserve(order.size());
    admit(properties.capacity() - order.size(), sizeof(ObjectDescriptor));
    for (std::size_t i = 0; i < order.size(); ++i) {
      step();
      remap[order[i]] = {static_cast<std::uint32_t>(i)};
      properties.push_back(std::move(result.properties[order[i]]));
    }
    result.properties = std::move(properties);
    for (auto& event : result.events) {
      step();
      event.property = remap[event.property.value];
    }
    std::sort(
        result.events.begin(), result.events.end(),
        [&](const auto& a, const auto& b) {
          step();
          return std::tuple(result.properties[a.property.value].allocation,
                            Position(a.position)) <
                 std::tuple(result.properties[b.property.value].allocation,
                            Position(b.position));
        });
    result.allocated_bytes = initial.bytes - budget.bytes;
    result.work = initial.work - budget.work;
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
