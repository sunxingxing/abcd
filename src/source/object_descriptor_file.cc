// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "literal_plan.h"
#include "object_descriptor_file.h"
#include "accessor_key_call.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/abc/pool_reference.h"
#include "abcd/abc/profile_capabilities.h"
#include "../analysis/guarded_reads.h"
namespace abcd::source {
namespace {
using Error = ObjectDescriptorError;
class Reader {
 public:
  template <class T>
  void Reserve(std::vector<T>& values, std::size_t n) {
    values.reserve(n);
  }
  template <class E>
  [[noreturn]] static void Fail(E error) {
    throw ObjectDescriptorReadFailure{error};
  }
  template <class T, class... E>
  T Take(std::variant<T, E...>&& value) {
    return std::visit(
        [](auto&& item) -> T {
          using V = std::decay_t<decltype(item)>;
          if constexpr (std::is_same_v<V, T>)
            return std::move(item);
          else
            Fail(item);
        },
        std::move(value));
  }
  ObjectDescriptorPlan Run(const analysis::ValueProgram& graph,
                           const MethodConstants& constants,
                           std::span<const analysis::GuardedRead> guarded) {
    if (!abc::HasPinnedRuntimeSemantics(constants.header.profile))
      Fail(Error::kInput);
    ObjectDescriptorPlan result;
    result.revision = graph.revision;
    result.cfg_revision = graph.cfg_revision;
    auto found =
        Take(FindMemberDefinitions(graph, DefinitionReceiver::kObject));
    result.sites = std::move(found.sites);
    result.projection =
        Take(ProjectObjectDefinitions(graph, result.sites, guarded));
    std::vector<analysis::OpId> allocations;
    std::vector<abc::PoolIndex> slots;
    Reserve(allocations, result.sites.size());
    const auto fields = result.projection.data_definitions.size();
    if (fields > std::numeric_limits<std::size_t>::max() - result.sites.size())
      Fail(Error::kResourceLimit);
    Reserve(slots, result.sites.size() + fields);
    for (const auto& site : result.sites) {
      allocations.push_back(site.creation);
      if (const auto* named = std::get_if<abc::PoolIndex>(&site.key)) slots.push_back(*named);
    }
    const auto field_slot = [&](const MemberDefinitionProjection::DataDefinition& field)
        -> std::optional<abc::PoolIndex> {
      const auto& operation = graph.ops[field.definition.value].operation;
      if (const auto* write = std::get_if<analysis::ValueOwnWrite>(&operation)) return write->name;
      if (!IsComputedDataDefinition(operation) && !std::holds_alternative<analysis::ValueCopyProperties>(operation)) Fail(Error::kInput);
      return std::nullopt;
    };
    for (const auto& field : result.projection.data_definitions) {
      if (const auto slot = field_slot(field)) slots.push_back(*slot);
    }
    const auto unique = [&]<class T>(std::vector<T>& ids) {
      std::sort(ids.begin(), ids.end(), [&](auto a, auto b) {
        return a < b;
      });
      ids.erase(std::unique(ids.begin(), ids.end(),
                            [&](auto a, auto b) {
                              return a == b;
                            }),
                ids.end());
    };
    unique(allocations);
    unique(slots);
    struct Key {
      abc::PoolIndex slot;
      std::u16string name;
    };
    std::vector<Key> keys;
    Reserve(keys, slots.size());
    for (auto slot : slots) {
      const auto reference = Take(abc::ResolvePoolReference(
          constants.file, constants.header, constants.index, constants.method,
          slot, abc::PoolEntityKind::kString));
      auto name = Take(abc::ReadStringEntity(
          constants.file, constants.header, reference.offset));
      keys.push_back({slot, std::move(name)});
    }
    Reserve(result.buffers, allocations.size());
    std::size_t count = result.sites.size() + fields;
    for (auto allocation : allocations) {
      const auto& op = graph.ops[allocation.value];
      const auto* object =
          std::get_if<analysis::ValueObjectAllocation>(&op.operation);
      if (!object || op.origin.value >= graph.origins.size())
        Fail(Error::kInput);
      ObjectDescriptorBuffer entry{allocation, {}};
      if (object->literal) {
        entry.buffer = Take(ReadObjectBuffer(
            {*object->literal}, graph.origins[op.origin.value].pc, constants, ObjectBufferMode::kDescriptors));
        if (entry.buffer->keys.size() >
            std::numeric_limits<std::size_t>::max() - count)
          Fail(Error::kResourceLimit);
        count += entry.buffer->keys.size();
      }
      result.buffers.push_back(std::move(entry));
    }
    std::vector<ObjectDescriptorUpdate> updates;
    Reserve(updates, count);
    // A false name flag does not prove that a call returns the buffered
    // key. Keep the seed as an independent occurrence in the original
    // order. Restrict this form to a single private getter installation.
    std::vector<bool> seeded;
    for (const auto& site : result.sites) {
      const auto* key = std::get_if<ComputedMemberKey>(&site.key);
      if (!key || !AccessorKeyCall(graph, key->use)) continue;
      if (seeded.empty()) seeded.resize(graph.ops.size());
      if (seeded[site.creation.value]) Fail(Error::kInput);
      seeded[site.creation.value] = true;
    }
    if (!seeded.empty()) {
      for (const auto& site : result.sites) {
        if (!seeded[site.creation.value]) continue;
        const auto* key = std::get_if<ComputedMemberKey>(&site.key);
        if (!key || !AccessorKeyCall(graph, key->use)) Fail(Error::kInput);
      }
      for (const auto& field : result.projection.data_definitions)
        if (seeded[field.allocation.value]) Fail(Error::kInput);
    }
    for (const auto& object : result.buffers) {
      const bool seed = !seeded.empty() && seeded[object.allocation.value];
      if (seed && (!object.buffer || object.buffer->keys.empty() || !IsBufferAccessor(*object.buffer, 0)))
        Fail(Error::kInput);
      if (!object.buffer) continue;
      const auto& buffer = *object.buffer;
      for (std::size_t key = 0; key < buffer.keys.size(); ++key) {
        if (key > UINT32_MAX) Fail(Error::kResourceLimit);
        const BufferPropertyIndex index{static_cast<std::uint32_t>(key)};
        ObjectDescriptorValue value = index;
        if (seed) {
          if ((key && IsBufferAccessor(buffer, key)) || IsBufferMethod(buffer, key)) Fail(Error::kInput);
        } else if (IsBufferAccessor(buffer, key)) value = AccessorDefinition{};
        updates.push_back({object.allocation, buffer.keys[key], index, value});
      }
    }
    const auto key_name = [&](abc::PoolIndex slot) -> std::u16string_view {
      const auto key = std::lower_bound(keys.begin(), keys.end(), slot,
                                        [&](const auto& key, auto slot) {
                                          return key.slot < slot;
                                        });
      if (key == keys.end() || key->slot != slot) Fail(Error::kInput);
      return key->name;
    };
    for (const auto& site : result.sites) {
      if (const auto* computed = std::get_if<ComputedMemberKey>(&site.key)) {
        if (const auto* pair = std::get_if<AccessorDefinition>(&site.members);
            pair && bool(pair->getter) == bool(pair->setter)) Fail(Error::kInput);
        updates.push_back({site.creation, {}, site.order, ComputedObjectMethod{*computed, site.members}});
        continue;
      }
      const auto value = std::visit(
          [](const auto& member) -> ObjectDescriptorValue { return member; },
          site.members);
      updates.push_back({site.creation, key_name(std::get<abc::PoolIndex>(site.key)), site.order, value});
    }
    for (const auto& field : result.projection.data_definitions) {
      if (const auto slot = field_slot(field)) {
        updates.push_back({field.allocation, key_name(*slot), field.order, ObjectDataWrite{field.definition}});
      } else if (const auto& op = graph.ops[field.definition.value]; IsComputedDataDefinition(op.operation)) {
        // A runtime key may alias any existing descriptor. Replay the
        // occurrence at its proven position instead of merging by name.
        updates.push_back({field.allocation, {}, field.order, ObjectDataWrite{field.definition,
            ComputedMemberKey{analysis::UseId{op.first_use.value + 1}}}});
      } else {
        const auto& mutation = std::get<analysis::ValueCopyProperties>(graph.ops[field.definition.value].operation);
        updates.push_back({field.allocation, {}, field.order, ObjectMutationDefinition{field.definition, mutation.kind}});
      }
    }
    result.state = Take(FoldObjectDescriptors(updates));
    for (const auto& property : result.state.properties) {
      const auto* accessor = std::get_if<AccessorDefinition>(&property.value);
      if (accessor && !accessor->getter && !accessor->setter)
        Fail(Error::kInput);
    }
    result.property_order = Take(OrderObjectProperties(result.state));
    return result;
  }

 private:
};
}  // namespace
bool ObjectDescriptorPlan::BindResidualConstants(const analysis::ValueProgram& original,
    const analysis::ValueProgram& residual) {
  if (original.revision != revision || original.cfg_revision != cfg_revision) return false;
  for (const auto& entry : buffers) {
    const auto allocation = [&](const analysis::ValueProgram& graph) -> const analysis::ValueOp* {
      if (entry.allocation.value >= graph.ops.size()) return nullptr;
      const auto& op = graph.ops[entry.allocation.value];
      if (op.life != analysis::ValueLife::kLive || op.origin.value >= graph.origins.size()) return nullptr;
      return &op;
    };
    const auto* before = allocation(original);
    const auto* after = allocation(residual);
    if (!before || !after) return false;
    const auto* old_buffer = std::get_if<analysis::ValueObjectAllocation>(&before->operation);
    const auto* new_buffer = std::get_if<analysis::ValueObjectAllocation>(&after->operation);
    if (!old_buffer || !new_buffer || *old_buffer != *new_buffer ||
        entry.buffer.has_value() != new_buffer->literal.has_value()) return false;
    const auto& old_site = original.origins[before->origin.value];
    const auto& new_site = residual.origins[after->origin.value];
    if (old_site.site != new_site.site || old_site.pc != new_site.pc ||
        old_site.original != new_site.original || old_site.disposition != new_site.disposition) return false;
  }
  residual_revision_.emplace(residual.revision, residual.cfg_revision);
  return true;
}

bool ObjectDescriptorPlan::MatchesConstants(const analysis::ValueProgram& graph) const {
  return (graph.revision == revision && graph.cfg_revision == cfg_revision) ||
      residual_revision_ == std::pair{graph.revision, graph.cfg_revision};
}

std::variant<ObjectDescriptorPlan, ObjectDescriptorReadFailure>
ReadObjectDescriptors(const analysis::ValueProgram& graph,
                      const MethodConstants& constants,
                      std::span<const analysis::GuardedRead> guarded) {
  try {
    return Reader{}.Run(graph, constants, guarded);
  } catch (const ObjectDescriptorReadFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return ObjectDescriptorReadFailure{Error::kResourceLimit};
  } catch (const std::length_error&) {
    return ObjectDescriptorReadFailure{Error::kResourceLimit};
  }
}
}  // namespace abcd::source
