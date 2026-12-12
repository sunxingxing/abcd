// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/class_method_sites.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>

#include "abcd/analysis/class_creation.h"
#include "abcd/analysis/creation_site_instructions.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/abc/string_entity.h"

namespace abcd::analysis {
namespace {
struct ClassReference {
  abc::EntityOffset creator;
  abc::CodeOffset pc;
  abc::EntityOffset literal;
  ClassCreation creation;
};
template <class T, class... Alternatives>
T Take(std::variant<Alternatives...> result) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  std::visit([](const auto& error) {
    if constexpr (!std::is_same_v<std::decay_t<decltype(error)>, T>) throw ClassSiteFailure{error};
  }, result);
  throw ClassSiteFailure{ClassSiteError::kMalformedCreation};
}
template <class Visit>
void ScanClasses(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index,
    const CreationSiteInstructions* instructions, Visit visit) {
  const auto publish = [&](abc::EntityOffset creator, abc::CodeOffset pc,
                           const ClassCreation& creation, std::uint64_t frame_size) {
    if (creation.parent.value >= frame_size)
      throw ClassSiteFailure{ClassSiteError::kMalformedCreation};
    visit(creator, pc, creation);
  };
  if (instructions) {
    for (const auto& site : instructions->Classes()) {
      publish(site.creator, site.pc, site.action, site.frame_size);
    }
    return;
  }
  for (const auto& method : index.methods) {
    if (!method.code) continue;
    const auto failure = abc::VisitMethodInstructions(
        file, header.profile, *method.code,
        [&](const abc::BodyInstruction& instruction) {
          const auto lifted = LiftClassCreation(instruction.decoded);
          if (const auto* creation = std::get_if<ClassCreation>(&lifted)) {
            const auto registers = static_cast<std::uint64_t>(method.code->registers) + method.code->arguments;
            publish(method.offset, instruction.offset, *creation, registers);
          } else if (std::get<CreationError>(lifted) != CreationError::kUnsupportedOpcode) {
            throw ClassSiteFailure{ClassSiteError::kMalformedCreation};
          }
          return true;
        });
    if (failure) throw ClassSiteFailure{*failure};
  }
}
template <class Visit>
void ScanMembers(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    std::span<const ClassReference> references, Visit visit) {
  for (std::size_t first = 0; first < references.size();) {
    auto end = first + 1;
    while (end < references.size() && references[end].literal == references[first].literal && references[end].creation.kind == references[first].creation.kind) { ++end; }
    const auto& literal = *Take<const abc::LiteralArray*>(abc::ReadLiteralArrayView(file, header, references[first].literal));
    const auto members = Take<abc::ClassBuffer>(abc::DecodeClassLiteral(literal, references[first].creation.kind));
    if (members.properties.size() > std::numeric_limits<std::uint32_t>::max())
      throw ClassSiteFailure{ClassSiteError::kResourceLimit};
    for (std::size_t p = 0; p < members.properties.size(); ++p) {
      const auto& property = members.properties[p];
      const auto* method = std::get_if<abc::ClassMethod>(&property.value);
      if (!method) continue;
      const auto target = lookup.Find(method->target);
      if (!target || target->value >= index.methods.size() || index.methods[target->value].offset != method->target)
        throw ClassSiteFailure{ClassSiteError::kTargetMissing};
      visit(references.subspan(first, end - first), static_cast<std::uint32_t>(p), property, *method);
    }
    first = end;
  }
}
}  // namespace

ClassSiteRange ClassMethodSites::Find(abc::EntityOffset method) const {
  const auto first = std::lower_bound(sites_.begin(), sites_.end(), method,
      [](const auto& site, auto target) { return site.target < target; });
  const auto end = std::upper_bound(first, sites_.end(), method,
      [](auto target, const auto& site) { return target < site.target; });
  return {{static_cast<std::uint32_t>(first - sites_.begin())}, static_cast<std::uint32_t>(end - first)};
}
std::optional<ClassSiteId> ClassMethodSites::FindOccurrence(abc::EntityOffset target,
    abc::EntityOffset creator, abc::CodeOffset pc, std::uint32_t property) const {
  const auto key = std::tuple{target, creator, pc, property};
  const auto found = std::lower_bound(sites_.begin(), sites_.end(), key,
      [](const auto& site, const auto& value) {
        return std::tuple{site.target, site.creator, site.pc, site.property} < value;
      });
  if (found == sites_.end() || std::tuple{found->target, found->creator, found->pc, found->property} != key)
    return {};
  return ClassSiteId{static_cast<std::uint32_t>(found - sites_.begin())};
}
std::shared_ptr<const IndexedSendableLiteral> ClassMethodSites::SendableLiteral(abc::EntityOffset literal) const {
  const auto found = std::lower_bound(sendable_.begin(),sendable_.end(),literal,
      [](const auto& entry,auto key){return entry->literal<key;});
  return found!=sendable_.end() && (*found)->literal==literal ? *found : nullptr;
}
std::variant<ClassMethodSites, ClassSiteFailure> ClassMethodSites::Build(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const CreationSiteInstructions* instructions) {
  try {
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout))
      return ClassSiteFailure{abc::MetadataError::kUnsupportedProfile};
    if (file.Size() != header.file_size || file.CheckUnchanged())
      return ClassSiteFailure{abc::MetadataError::kFileChanged};
    if (instructions && !instructions->Matches(file, header, index)) instructions = nullptr;
    std::size_t references_count = 0, sendable_creators_count = 0, ordinary_creators_count = 0;
    std::optional<abc::EntityOffset> previous_sendable_creator, previous_ordinary_creator;
    ScanClasses(file, header, index, instructions, [&](auto method, auto, auto creation) {
      ++references_count;
      if (creation.kind == abc::ClassKind::kSendable && previous_sendable_creator != method) {
        previous_sendable_creator = method;
        ++sendable_creators_count;
      }
      if (creation.kind == abc::ClassKind::kOrdinary && previous_ordinary_creator != method) {
        previous_ordinary_creator = method;
        ++ordinary_creators_count;
      }
    });
    std::vector<ClassReference> references;
    references.reserve(references_count);
    ClassMethodSites result;
    const auto retain_open_creator = [&](abc::EntityOffset creator) {
      auto& open = result.open_creators_;
      if (open.size() == open.capacity()) {
        if (open.size() > std::numeric_limits<std::size_t>::max() / 2)
          throw ClassSiteFailure{ClassSiteError::kResourceLimit};
        const auto previous = open.capacity();
        const auto capacity = std::max(std::size_t{1}, previous * 2);
        open.reserve(capacity);
      }
      open.push_back(creator);
    };
    const auto same_record = [&](abc::EntityOffset creator, abc::EntityOffset target) {
      const auto parent = lookup.Find(creator);
      const auto child = lookup.Find(target);
      return parent && parent->value < index.methods.size() && child && child->value < index.methods.size() &&
          index.methods[parent->value].owner_offset == index.methods[child->value].owner_offset;
    };
    result.sendable_creators_.reserve(sendable_creators_count);
    result.ordinary_creators_.reserve(ordinary_creators_count);
    ScanClasses(file, header, index, instructions, [&](auto method, auto pc, auto creation) {
      if (references.size() == references_count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
      const auto target = Take<abc::PoolReference>(abc::ResolvePoolReference(
          file, header, index, method, creation.literal, abc::PoolEntityKind::kLiteralArray));
      references.push_back({method, pc, target.offset, creation});
      const auto constructor = abc::ResolvePoolReference(file, header, index, method,
          creation.constructor, abc::PoolEntityKind::kMethod);
      const auto* resolved = std::get_if<abc::PoolReference>(&constructor);
      if (!resolved || !same_record(method, resolved->offset)) retain_open_creator(method);
      auto& creators = result.sendable_creators_;
      if (creation.kind == abc::ClassKind::kSendable && (creators.empty() || creators.back() != method)) {
        if (creators.size() == sendable_creators_count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
        creators.push_back(method);
      }
      auto& ordinary = result.ordinary_creators_;
      if (creation.kind == abc::ClassKind::kOrdinary && (ordinary.empty() || ordinary.back() != method)) {
        if (ordinary.size() == ordinary_creators_count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
        ordinary.push_back(method);
      }
    });
    if (references.size() != references_count || result.sendable_creators_.size() != sendable_creators_count ||
        result.ordinary_creators_.size() != ordinary_creators_count)
      throw ClassSiteFailure{abc::MetadataError::kFileChanged};
    std::sort(result.sendable_creators_.begin(), result.sendable_creators_.end(), [&](auto a, auto b) {
      return a < b;
    });
    std::ranges::sort(result.ordinary_creators_);
    std::sort(references.begin(), references.end(), [&](const auto& a, const auto& b) {
      return std::tuple{a.literal, a.creation.kind, a.creator, a.pc} < std::tuple{b.literal, b.creation.kind, b.creator, b.pc};
    });
    // Decode each unique buffer twice: first admit the exact occurrence output,
    // then populate it. Reused buffers are never decoded per member or method.
    std::size_t count = 0;
    ScanMembers(file, header, index, lookup, references,
        [&](auto sites, auto, const auto&, const auto&) {
          if (sites.size() > std::numeric_limits<std::uint32_t>::max() - count)
            throw ClassSiteFailure{ClassSiteError::kResourceLimit};
          count += sites.size();
        });
    result.sites_.reserve(count);
    ScanMembers(file, header, index, lookup, references,
        [&](auto sites, auto property_index, const auto& property, const auto& method) {
          for (const auto& site : sites) {
            if (result.sites_.size() >= count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
            result.sites_.push_back({method.target, site.creator, site.pc, site.literal,
                                    property_index, property.key, method.kind, property.placement, method.length, site.creation});
            if (!same_record(site.creator, method.target)) retain_open_creator(site.creator);
          }
        });
    if (result.sites_.size() != count || file.CheckUnchanged())
      throw ClassSiteFailure{abc::MetadataError::kFileChanged};
    std::sort(result.sites_.begin(), result.sites_.end(), [&](const auto& a, const auto& b) {
      return std::tuple{a.target, a.creator, a.pc, a.property} < std::tuple{b.target, b.creator, b.pc, b.property};
    });
    // Shared immutable original literal index. Creators already own their
    // decoded SemanticMethod, so no per-creation body decoding is necessary.
    std::size_t literals = 0;
    for (std::size_t i = 0; i < references.size(); ++i) {
      if (references[i].creation.kind == abc::ClassKind::kSendable &&
          (!i || references[i-1].literal != references[i].literal ||
           references[i-1].creation.kind != references[i].creation.kind)) ++literals;
    }
    result.sendable_.reserve(literals);
    for (std::size_t i = 0; i < references.size(); ++i) {
      const auto& reference = references[i];
      if (reference.creation.kind != abc::ClassKind::kSendable ||
          (i && references[i-1].literal == reference.literal && references[i-1].creation.kind == reference.creation.kind)) continue;
      const auto& literal = *Take<const abc::LiteralArray*>(abc::ReadLiteralArrayView(file, header, reference.literal));
      auto members = Take<abc::ClassBuffer>(abc::DecodeClassLiteral(literal, reference.creation.kind));
      if (!members.field_types) throw ClassSiteFailure{ClassSiteError::kMalformedCreation};
      const auto& field_literal = *Take<const abc::LiteralArray*>(abc::ReadLiteralArrayView(file, header, *members.field_types));
      auto decoded=abc::DecodeSendableFields(field_literal);
      std::optional<abc::SendableFieldFailure> field_failure;
      std::optional<std::uint32_t> field_mask;
      abc::SendableFields fields;
      if(const auto* error=std::get_if<abc::SendableFieldFailure>(&decoded)) {
        if(error->kind==abc::SendableFieldError::kResourceLimit || error->kind==abc::SendableFieldError::kWorkLimit)
          throw ClassSiteFailure{*error};
        field_failure=*error;
        if(error->field) {
          const auto mask=std::size_t(*error->field)*2+1;
          if(mask<field_literal.entries.size())if(const auto* raw=std::get_if<abc::LiteralBits>(&field_literal.entries[mask].value);raw && raw->value<=UINT32_MAX)
            field_mask=static_cast<std::uint32_t>(raw->value);
        }
      } else {
        fields=std::get<abc::SendableFields>(std::move(decoded));
      }
      // Resolve each distinct key once: aliases of a long string do not
      // multiply input reads or retained text by the number of fields.
      std::vector<abc::EntityOffset> keys;keys.reserve(fields.fields.size());
      for(const auto& field:fields.fields){keys.push_back(std::get<abc::EntityOffset>(field.key.value));}
      std::sort(keys.begin(),keys.end(),[&](auto a,auto b){return a<b;});
      keys.erase(std::unique(keys.begin(),keys.end(),[&](auto a,auto b){return a==b;}),keys.end());
      std::vector<SendableFieldName> names;names.reserve(keys.size());
      for(const auto key:keys) {
        auto text=Take<std::u16string>(abc::ReadStringEntity(file,header,key));
        names.push_back({key,std::move(text)});
      }
      auto original=std::make_shared<IndexedSendableLiteral>(
          IndexedSendableLiteral{reference.literal,std::move(members),std::move(fields),std::move(names),field_failure,field_mask});
      result.sendable_.push_back(std::move(original));
    }
    std::sort(result.open_creators_.begin(), result.open_creators_.end(), [&](auto a, auto b) {
      return a < b;
    });
    result.open_creators_.erase(std::unique(result.open_creators_.begin(), result.open_creators_.end()),
        result.open_creators_.end());
    return result;
  } catch (const ClassSiteFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return ClassSiteFailure{ClassSiteError::kResourceLimit};
  } catch (const std::length_error&) { return ClassSiteFailure{ClassSiteError::kResourceLimit}; }
}
}  // namespace abcd::analysis
