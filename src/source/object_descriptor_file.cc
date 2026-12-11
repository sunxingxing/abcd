// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_descriptor_file.h"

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
  explicit Reader(analysis::SemanticBudget budget)
      : initial_(budget), left_(budget) {}
  void Step(std::uint64_t n = 1) {
    if (n > left_.work) Fail(Error::kWorkLimit);
    left_.work -= n;
  }
  void Admit(std::size_t n, std::size_t width = 1) {
    if (n > left_.bytes / width) Fail(Error::kResourceLimit);
    left_.bytes -= n * width;
  }
  template <class T>
  void Reserve(std::vector<T>& values, std::size_t n) {
    Admit(n, sizeof(T));
    values.reserve(n);
    Admit(values.capacity() - n, sizeof(T));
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
        Take(FindMemberDefinitions(graph, DefinitionReceiver::kObject, left_));
    Admit(found.allocated_bytes);
    Step(found.work);
    result.sites = std::move(found.sites);
    result.projection =
        Take(ProjectObjectDefinitions(graph, result.sites, left_, guarded));
    Admit(result.projection.allocated_bytes);
    Step(result.projection.work);
    std::vector<analysis::OpId> allocations;
    std::vector<abc::PoolIndex> slots;
    Reserve(allocations, result.sites.size());
    const auto fields = result.projection.data_definitions.size();
    if (fields > std::numeric_limits<std::size_t>::max() - result.sites.size())
      Fail(Error::kResourceLimit);
    Reserve(slots, result.sites.size() + fields);
    for (const auto& site : result.sites) {
      Step();
      allocations.push_back(site.creation);
      if (const auto* named = std::get_if<abc::PoolIndex>(&site.key)) slots.push_back(*named);
    }
    const auto field_slot = [&](const MemberDefinitionProjection::DataDefinition& field)
        -> std::optional<abc::PoolIndex> {
      const auto& operation = graph.ops[field.definition.value].operation;
      if (const auto* write = std::get_if<analysis::ValueOwnWrite>(&operation)) return write->name;
      if (!std::holds_alternative<analysis::ValueCopyProperties>(operation)) Fail(Error::kInput);
      return std::nullopt;
    };
    for (const auto& field : result.projection.data_definitions) {
      Step();
      if (const auto slot = field_slot(field)) slots.push_back(*slot);
    }
    const auto unique = [&]<class T>(std::vector<T>& ids) {
      std::sort(ids.begin(), ids.end(), [&](auto a, auto b) {
        Step();
        return a < b;
      });
      ids.erase(std::unique(ids.begin(), ids.end(),
                            [&](auto a, auto b) {
                              Step();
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
      Step(1 + std::bit_width(constants.index.regions.size()));
      const auto reference = Take(abc::ResolvePoolReference(
          constants.file, constants.header, constants.index, constants.method,
          slot, abc::PoolEntityKind::kString));
      auto name = Take(abc::ReadStringEntity(
          constants.file, constants.header, reference.offset,
          {std::min(left_.bytes, constants.string_budget.bytes)}));
      Step(name.size());
      Admit(name.capacity() + 1, sizeof(char16_t));
      keys.push_back({slot, std::move(name)});
    }
    Reserve(result.buffers, allocations.size());
    std::size_t count = result.sites.size() + fields;
    for (auto allocation : allocations) {
      Step();
      const auto& op = graph.ops[allocation.value];
      const auto* object =
          std::get_if<analysis::ValueObjectAllocation>(&op.operation);
      if (!object || op.origin.value >= graph.origins.size())
        Fail(Error::kInput);
      ObjectDescriptorBuffer entry{allocation, {}};
      if (object->literal) {
        entry.buffer = Take(ReadObjectBuffer(
            {*object->literal}, graph.origins[op.origin.value].pc, constants,
            {left_.bytes, left_.work}, ObjectBufferMode::kDescriptors));
        Admit(entry.buffer->allocated_bytes);
        Step(entry.buffer->work);
        if (entry.buffer->keys.size() >
            std::numeric_limits<std::size_t>::max() - count)
          Fail(Error::kResourceLimit);
        count += entry.buffer->keys.size();
      }
      result.buffers.push_back(std::move(entry));
    }
    std::vector<ObjectDescriptorUpdate> updates;
    Reserve(updates, count);
    for (const auto& object : result.buffers) {
      Step();
      if (!object.buffer) continue;
      const auto& buffer = *object.buffer;
      for (std::size_t key = 0; key < buffer.keys.size(); ++key) {
        Step();
        if (key > UINT32_MAX) Fail(Error::kResourceLimit);
        const BufferPropertyIndex index{static_cast<std::uint32_t>(key)};
        ObjectDescriptorValue value = index;
        if (IsBufferAccessor(buffer, key)) value = AccessorDefinition{};
        updates.push_back({object.allocation, buffer.keys[key], index, value});
      }
    }
    const auto key_name = [&](abc::PoolIndex slot) -> std::u16string_view {
      const auto key = std::lower_bound(keys.begin(), keys.end(), slot,
                                        [&](const auto& key, auto slot) {
                                          Step();
                                          return key.slot < slot;
                                        });
      if (key == keys.end() || key->slot != slot) Fail(Error::kInput);
      return key->name;
    };
    for (const auto& site : result.sites) {
      Step();
      if (const auto* computed = std::get_if<ComputedMemberKey>(&site.key)) {
        const auto* method = std::get_if<MethodDefinition>(&site.members);
        if (!method) Fail(Error::kInput);
        updates.push_back({site.creation, {}, site.order, ComputedObjectMethod{*computed, *method}});
        continue;
      }
      const auto value = std::visit(
          [](const auto& member) -> ObjectDescriptorValue { return member; },
          site.members);
      updates.push_back({site.creation, key_name(std::get<abc::PoolIndex>(site.key)), site.order, value});
    }
    for (const auto& field : result.projection.data_definitions) {
      Step();
      if (const auto slot = field_slot(field)) {
        updates.push_back({field.allocation, key_name(*slot), field.order, ObjectDataWrite{field.definition}});
      } else {
        const auto& mutation = std::get<analysis::ValueCopyProperties>(graph.ops[field.definition.value].operation);
        updates.push_back({field.allocation, {}, field.order, ObjectMutationDefinition{field.definition, mutation.kind}});
      }
    }
    result.state = Take(FoldObjectDescriptors(updates, left_));
    Admit(result.state.allocated_bytes);
    Step(result.state.work);
    for (const auto& property : result.state.properties) {
      Step();
      const auto* accessor = std::get_if<AccessorDefinition>(&property.value);
      if (accessor && !accessor->getter && !accessor->setter)
        Fail(Error::kInput);
    }
    result.property_order = Take(OrderObjectProperties(result.state, left_));
    Admit(result.property_order.allocated_bytes);
    Step(result.property_order.work);
    result.allocated_bytes = initial_.bytes - left_.bytes;
    result.work = initial_.work - left_.work;
    return result;
  }

 private:
  analysis::SemanticBudget initial_, left_;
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
                      analysis::SemanticBudget budget,
                      std::span<const analysis::GuardedRead> guarded) {
  try {
    return Reader(budget).Run(graph, constants, guarded);
  } catch (const ObjectDescriptorReadFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return ObjectDescriptorReadFailure{Error::kResourceLimit};
  } catch (const std::length_error&) {
    return ObjectDescriptorReadFailure{Error::kResourceLimit};
  }
}
}  // namespace abcd::source
