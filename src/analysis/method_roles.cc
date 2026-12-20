// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/method_roles.h"

#include <algorithm>
#include <new>
#include <memory_resource>
#include <type_traits>
#include <vector>

#include "abcd/corpus/abc_file.h"
#include "method_role_uses.h"
#include "../sparse_id_set.h"

namespace abcd::analysis {
namespace {
template <typename T, typename... V>
T Take(std::variant<V...> value) {
  if (!std::holds_alternative<T>(value))
    std::visit(
        [](const auto& item) {
          if constexpr (!std::is_same_v<std::decay_t<decltype(item)>, T>)
            throw MethodRoleFailure{item};
        },
        value);
  return std::get<T>(std::move(value));
}
template <typename Use>
void Scan(const corpus::AbcFile& file, const abc::Header& header,
          const abc::MetadataIndex& index, const CreationSiteInstructions* instructions, Use use) {
  if (instructions) {
    for (const auto& use_site : instructions->RoleUses())
      use(use_site.caller, use_site.slot, use_site.kind);
    return;
  }
  for (const auto& method : index.methods) {
    if (!method.code) continue;
    const auto failure = abc::VisitMethodInstructions(
        file, header.profile, *method.code,
        [&](const abc::BodyInstruction& instruction) {
          if (!VisitMethodRoleUses(method.offset, instruction.decoded, [&](MethodRoleUse site) {
                use(site.caller, site.slot, site.kind);
                return true;
              })) throw MethodRoleFailure{MethodRoleError::kLegacyLiteral};
          return true;
        });
    if (failure) throw MethodRoleFailure{*failure};
  }
}
std::optional<MethodRole> Role(abc::LiteralTag tag) {
  switch (tag) {
    case abc::LiteralTag::kMethod:
      return MethodRole::kOrdinary;
    case abc::LiteralTag::kGeneratorMethod:
      return MethodRole::kGenerator;
    case abc::LiteralTag::kAsyncGeneratorMethod:
      return MethodRole::kAsyncGenerator;
    case abc::LiteralTag::kGetter:
      return MethodRole::kGetter;
    case abc::LiteralTag::kSetter:
      return MethodRole::kSetter;
    // Nested arrays are traversed by the caller (offset form); the header
    // buffer-index form needs the header literal index and stays refused.
    case abc::LiteralTag::kLiteralArray:
      return {};
    case abc::LiteralTag::kLiteralBufferIndex:
      throw MethodRoleFailure{MethodRoleError::kNestedLiteral};
    case abc::LiteralTag::kBoolean:
    case abc::LiteralTag::kInteger:
    case abc::LiteralTag::kFloat:
    case abc::LiteralTag::kDouble:
    case abc::LiteralTag::kString:
    case abc::LiteralTag::kAccessor:
    case abc::LiteralTag::kMethodAffiliate:
    case abc::LiteralTag::kBuiltinTypeIndex:
    case abc::LiteralTag::kImplements:
    case abc::LiteralTag::kNull:
      return {};
  }
  throw MethodRoleFailure{abc::MetadataError::kUnknownTag};
}
}  // namespace
std::variant<MethodRoleIndex, MethodRoleFailure> MethodRoleIndex::Build(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup, const CreationSiteInstructions* instructions) {
  try {
    if (header.kind != abc::AbcKind::kDynamic ||
        !std::holds_alternative<abc::DynamicLayout>(header.layout))
      return MethodRoleFailure{abc::MetadataError::kUnsupportedProfile};
    if (file.Size() != header.file_size || file.CheckUnchanged())
      return MethodRoleFailure{abc::MetadataError::kFileChanged};
    if (instructions && !instructions->Matches(file, header, index)) instructions = nullptr;
    MethodRoleIndex result;
    result.count_ = index.methods.size();
    result.roles_ = std::make_unique<MethodRole[]>(result.count_);
    // Count literal and constructor references before allocating; no hash table
    // or geometric resize peak. Constructor slots need no retained offset.
    std::size_t count = 0;
    if (!instructions) {
      Scan(file, header, index, nullptr,
           [&](abc::EntityOffset, abc::PoolIndex, abc::PoolEntityKind kind) {
             if (kind == abc::PoolEntityKind::kMethod) return;
             ++count;
           });
    }
    auto literals = count ? std::make_unique<abc::EntityOffset[]>(count) : nullptr;
    const auto mark = [&](abc::EntityOffset target, MethodRole role) {
      const auto position = lookup.Find(target);
      if (!position)
        throw MethodRoleFailure{abc::MethodTargetError::kTargetMissing};
      if (position->value >= result.count_ ||
          index.methods[position->value].offset != target)
        throw MethodRoleFailure{abc::MethodTargetError::kIndexMismatch};
      auto& recorded = result.roles_[position->value];
      if (recorded == MethodRole::kUnseen)
        recorded = role;
      else if (recorded != role)
        recorded = MethodRole::kConflict;
    };
    // Each literal array is read once, including arrays nested through
    // kLiteralArray entries (24.0 emits them). Arrays are deduplicated on enqueue.
    // O((A + E) log A) for A distinct arrays and E nested
    // references; cycles and shared subarrays are visited once.
    std::pmr::monotonic_buffer_resource groups(std::pmr::new_delete_resource());
    SparseIdSet<abc::EntityOffset> visited(&groups);
    std::vector<abc::EntityOffset> pending;
    const auto enqueue = [&](abc::EntityOffset target) {
      if (!visited.Insert(target)) return;
      if (pending.size() == pending.capacity()) {
        const auto grown = pending.empty() ? std::size_t{16} : pending.size() * 2;
        pending.reserve(grown);
      }
      pending.push_back(target);
    };
    std::size_t next = 0;
    Scan(file, header, index, instructions,
         [&](abc::EntityOffset method, abc::PoolIndex slot, abc::PoolEntityKind kind) {
           const auto target = Take<abc::PoolReference>(
               abc::ResolvePoolReference(file, header, index, method, slot, kind)).offset;
           if (kind == abc::PoolEntityKind::kMethod) {
             mark(target, MethodRole::kConstructor);
           } else if (instructions) {
             enqueue(target);
           } else {
             if (next >= count) throw MethodRoleFailure{abc::MetadataError::kFileChanged};
             literals[next++] = target;
           }
         });
    if (next != count) return MethodRoleFailure{abc::MetadataError::kFileChanged};
    for (std::size_t index = 0; index < next; ++index) enqueue(literals[index]);
    literals.reset();
    while (!pending.empty()) {
      const auto current = pending.back();
      pending.pop_back();
      const auto& literal = *Take<const abc::LiteralArray*>(
          abc::ReadLiteralArrayView(file, header, current));
      for (const auto& entry : literal.entries) {
        if (entry.tag == abc::LiteralTag::kLiteralArray) {
          enqueue(std::get<abc::EntityOffset>(entry.value));
          continue;
        }
        const auto role = Role(entry.tag);
        if (!role) continue;
        const auto target = std::get<abc::EntityOffset>(entry.value);
        mark(target, *role);
      }
    }
    if (file.CheckUnchanged())
      return MethodRoleFailure{abc::MetadataError::kFileChanged};
    return result;
  } catch (const MethodRoleFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return MethodRoleFailure{MethodRoleError::kResourceLimit};
  }
}
}  // namespace abcd::analysis
