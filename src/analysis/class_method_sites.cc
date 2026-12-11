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
class SiteBudget {
 public:
  explicit SiteBudget(SemanticBudget budget) : remaining_(budget) {}
  void Step(std::uint64_t count = 1) {
    if (count > remaining_.work) throw ClassSiteFailure{ClassSiteError::kWorkLimit};
    remaining_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    if (count > remaining_.bytes / width) throw ClassSiteFailure{ClassSiteError::kResourceLimit};
    remaining_.bytes -= count * width;
  }
  void Release(std::size_t bytes) { remaining_.bytes += bytes; }
  [[nodiscard]] std::size_t Bytes() const { return remaining_.bytes; }
  [[nodiscard]] std::uint64_t Work() const { return remaining_.work; }
 private:
  SemanticBudget remaining_;
};
// The allocator charges the actual shared-control-block allocation before new.
// Deallocation never touches the construction-only budget pointer.
template<class T> struct IndexAllocator {
  using value_type=T;
  SiteBudget* budget;
  std::size_t* allocated=nullptr;
  explicit IndexAllocator(SiteBudget& b,std::size_t* a):budget(&b),allocated(a){}
  template<class U> IndexAllocator(const IndexAllocator<U>& o):budget(o.budget),allocated(o.allocated){}
  T* allocate(std::size_t n){budget->Admit(n,sizeof(T));*allocated+=n*sizeof(T);return std::allocator<T>{}.allocate(n);}
  void deallocate(T* p,std::size_t n){std::allocator<T>{}.deallocate(p,n);}
  template<class U> bool operator==(const IndexAllocator<U>& o)const{return budget==o.budget;}
};
template <class Visit>
void ScanClasses(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, SiteBudget& budget,
    const CreationSiteInstructions* instructions, Visit visit) {
  const auto publish = [&](abc::EntityOffset creator, abc::CodeOffset pc,
                           const ClassCreation& creation, std::uint64_t frame_size) {
    if (creation.parent.value >= frame_size)
      throw ClassSiteFailure{ClassSiteError::kMalformedCreation};
    visit(creator, pc, creation);
  };
  if (instructions) {
    for (const auto& site : instructions->Classes()) {
      budget.Step();
      publish(site.creator, site.pc, site.action, site.frame_size);
    }
    return;
  }
  for (const auto& method : index.methods) {
    budget.Step();
    if (!method.code) continue;
    budget.Step(method.code->instruction_bytes);
    const auto failure = abc::VisitMethodInstructions(
        file, header.profile, *method.code, {budget.Bytes()},
        [&](const abc::BodyInstruction& instruction, std::size_t, std::size_t&) {
          budget.Step();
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
    std::span<const ClassReference> references, SiteBudget& budget, Visit visit) {
  for (std::size_t first = 0; first < references.size();) {
    budget.Step();
    auto end = first + 1;
    while (end < references.size() && references[end].literal == references[first].literal && references[end].creation.kind == references[first].creation.kind) { budget.Step(); ++end; }
    const auto& literal = *Take<const abc::LiteralArray*>(abc::ReadLiteralArrayView(file, header, references[first].literal,
                                                                    {budget.Bytes()}));
    budget.Step(literal.entries.size());
    if (literal.entries.capacity() > budget.Bytes() / sizeof(abc::LiteralEntry))
      throw ClassSiteFailure{ClassSiteError::kResourceLimit};
    const auto bytes = budget.Bytes() - literal.entries.capacity() * sizeof(abc::LiteralEntry);
    const auto members = Take<abc::ClassBuffer>(abc::DecodeClassLiteral(literal, references[first].creation.kind, {bytes}));
    if (members.properties.size() > std::numeric_limits<std::uint32_t>::max())
      throw ClassSiteFailure{ClassSiteError::kResourceLimit};
    for (std::size_t p = 0; p < members.properties.size(); ++p) {
      budget.Step();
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
    SemanticBudget allowance, const CreationSiteInstructions* instructions) {
  try {
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout))
      return ClassSiteFailure{abc::MetadataError::kUnsupportedProfile};
    if (file.Size() != header.file_size || file.CheckUnchanged())
      return ClassSiteFailure{abc::MetadataError::kFileChanged};
    if (instructions && !instructions->Matches(file, header, index)) instructions = nullptr;
    SiteBudget budget(allowance);
    budget.Admit(1, sizeof(ClassMethodSites) + sizeof(std::vector<ClassReference>));
    std::size_t references_count = 0, sendable_creators_count = 0;
    std::optional<abc::EntityOffset> previous_sendable_creator;
    ScanClasses(file, header, index, budget, instructions, [&](auto method, auto, auto creation) {
      if (references_count >= budget.Bytes() / sizeof(ClassReference))
        throw ClassSiteFailure{ClassSiteError::kResourceLimit};
      ++references_count;
      if (creation.kind == abc::ClassKind::kSendable && previous_sendable_creator != method) {
        previous_sendable_creator = method;
        ++sendable_creators_count;
      }
    });
    budget.Admit(references_count, sizeof(ClassReference));
    std::vector<ClassReference> references;
    references.reserve(references_count);
    budget.Admit(references.capacity() - references_count, sizeof(ClassReference));
    ClassMethodSites result;
    const auto retain_open_creator = [&](abc::EntityOffset creator) {
      auto& open = result.open_creators_;
      if (open.size() == open.capacity()) {
        if (open.size() > std::numeric_limits<std::size_t>::max() / 2)
          throw ClassSiteFailure{ClassSiteError::kResourceLimit};
        const auto previous = open.capacity();
        const auto capacity = std::max(std::size_t{1}, previous * 2);
        budget.Admit(capacity, sizeof(abc::EntityOffset));
        open.reserve(capacity);
        budget.Admit(open.capacity() - capacity, sizeof(abc::EntityOffset));
        budget.Release(previous * sizeof(abc::EntityOffset));
      }
      open.push_back(creator);
    };
    const auto same_record = [&](abc::EntityOffset creator, abc::EntityOffset target) {
      budget.Step(2 * (std::bit_width(index.methods.size()) + 1));
      const auto parent = lookup.Find(creator);
      const auto child = lookup.Find(target);
      return parent && parent->value < index.methods.size() && child && child->value < index.methods.size() &&
          index.methods[parent->value].owner_offset == index.methods[child->value].owner_offset;
    };
    budget.Admit(sendable_creators_count, sizeof(abc::EntityOffset));
    result.sendable_creators_.reserve(sendable_creators_count);
    budget.Admit(result.sendable_creators_.capacity() - sendable_creators_count, sizeof(abc::EntityOffset));
    ScanClasses(file, header, index, budget, instructions, [&](auto method, auto pc, auto creation) {
      if (references.size() == references_count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
      const auto target = Take<abc::PoolReference>(abc::ResolvePoolReference(
          file, header, index, method, creation.literal, abc::PoolEntityKind::kLiteralArray));
      references.push_back({method, pc, target.offset, creation});
      budget.Step(std::bit_width(index.regions.size()) + 1);
      const auto constructor = abc::ResolvePoolReference(file, header, index, method,
          creation.constructor, abc::PoolEntityKind::kMethod);
      const auto* resolved = std::get_if<abc::PoolReference>(&constructor);
      if (!resolved || !same_record(method, resolved->offset)) retain_open_creator(method);
      auto& creators = result.sendable_creators_;
      if (creation.kind == abc::ClassKind::kSendable && (creators.empty() || creators.back() != method)) {
        if (creators.size() == sendable_creators_count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
        creators.push_back(method);
      }
    });
    if (references.size() != references_count || result.sendable_creators_.size() != sendable_creators_count)
      throw ClassSiteFailure{abc::MetadataError::kFileChanged};
    std::sort(result.sendable_creators_.begin(), result.sendable_creators_.end(), [&](auto a, auto b) {
      budget.Step(); return a < b;
    });
    std::sort(references.begin(), references.end(), [&](const auto& a, const auto& b) {
      budget.Step(); return std::tuple{a.literal, a.creation.kind, a.creator, a.pc} < std::tuple{b.literal, b.creation.kind, b.creator, b.pc};
    });
    // Decode each unique buffer twice: first admit the exact occurrence output,
    // then populate it. Reused buffers are never decoded per member or method.
    std::size_t count = 0;
    ScanMembers(file, header, index, lookup, references, budget,
        [&](auto sites, auto, const auto&, const auto&) {
          const auto limit = budget.Bytes() / sizeof(ClassMethodSite);
          if (sites.size() > limit - count ||
              sites.size() > std::numeric_limits<std::uint32_t>::max() - count)
            throw ClassSiteFailure{ClassSiteError::kResourceLimit};
          count += sites.size();
        });
    budget.Admit(count, sizeof(ClassMethodSite));
    result.sites_.reserve(count);
    budget.Admit(result.sites_.capacity() - count, sizeof(ClassMethodSite));
    ScanMembers(file, header, index, lookup, references, budget,
        [&](auto sites, auto property_index, const auto& property, const auto& method) {
          for (const auto& site : sites) {
            budget.Step();
            if (result.sites_.size() >= count) throw ClassSiteFailure{abc::MetadataError::kFileChanged};
            result.sites_.push_back({method.target, site.creator, site.pc, site.literal,
                                    property_index, property.key, method.kind, property.placement, method.length, site.creation});
            if (!same_record(site.creator, method.target)) retain_open_creator(site.creator);
          }
        });
    if (result.sites_.size() != count || file.CheckUnchanged())
      throw ClassSiteFailure{abc::MetadataError::kFileChanged};
    std::sort(result.sites_.begin(), result.sites_.end(), [&](const auto& a, const auto& b) {
      budget.Step();
      return std::tuple{a.target, a.creator, a.pc, a.property} < std::tuple{b.target, b.creator, b.pc, b.property};
    });
    // Shared immutable original literal index. Creators already own their
    // decoded SemanticMethod, so no per-creation body decoding is necessary.
    std::size_t literals = 0;
    for (std::size_t i = 0; i < references.size(); ++i) {
      budget.Step();
      if (references[i].creation.kind == abc::ClassKind::kSendable &&
          (!i || references[i-1].literal != references[i].literal ||
           references[i-1].creation.kind != references[i].creation.kind)) ++literals;
    }
    budget.Admit(literals, sizeof(decltype(result.sendable_)::value_type)); result.sendable_.reserve(literals);
    budget.Admit(result.sendable_.capacity()-literals, sizeof(decltype(result.sendable_)::value_type));
    for (std::size_t i = 0; i < references.size(); ++i) {
      budget.Step(); const auto& reference = references[i];
      if (reference.creation.kind != abc::ClassKind::kSendable ||
          (i && references[i-1].literal == reference.literal && references[i-1].creation.kind == reference.creation.kind)) continue;
      const auto& literal = *Take<const abc::LiteralArray*>(abc::ReadLiteralArrayView(file, header, reference.literal, {budget.Bytes()}));
      budget.Admit(literal.entries.capacity(), sizeof(abc::LiteralEntry)); budget.Step(literal.entries.size());
      auto members = Take<abc::ClassBuffer>(abc::DecodeClassLiteral(literal, reference.creation.kind, {budget.Bytes()}));
      budget.Admit(members.properties.capacity(), sizeof(abc::ClassProperty));
      if (!members.field_types) throw ClassSiteFailure{ClassSiteError::kMalformedCreation};
      const auto& field_literal = *Take<const abc::LiteralArray*>(abc::ReadLiteralArrayView(file, header, *members.field_types, {budget.Bytes()}));
      budget.Admit(field_literal.entries.capacity(), sizeof(abc::LiteralEntry)); budget.Step(field_literal.entries.size());
      auto decoded=abc::DecodeSendableFields(field_literal,{budget.Bytes(),budget.Work()});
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
        // DecodeSendableFields performs one fixed step and at most one per
        // pair; failed attempts have no retained arena. Charge that bound.
        budget.Step(field_literal.entries.size()+1);
      } else {
        fields=std::get<abc::SendableFields>(std::move(decoded));
        budget.Admit(fields.allocated_bytes,1);budget.Step(fields.work);
      }
      // Resolve each distinct key once: aliases of a long string do not
      // multiply input reads or retained text by the number of fields.
      budget.Admit(fields.fields.size(),sizeof(abc::EntityOffset));
      std::vector<abc::EntityOffset> keys;keys.reserve(fields.fields.size());
      budget.Admit(keys.capacity()-fields.fields.size(),sizeof(abc::EntityOffset));
      for(const auto& field:fields.fields){budget.Step();keys.push_back(std::get<abc::EntityOffset>(field.key.value));}
      std::sort(keys.begin(),keys.end(),[&](auto a,auto b){budget.Step();return a<b;});
      keys.erase(std::unique(keys.begin(),keys.end(),[&](auto a,auto b){budget.Step();return a==b;}),keys.end());
      budget.Admit(keys.size(),sizeof(SendableFieldName));
      std::vector<SendableFieldName> names;names.reserve(keys.size());
      budget.Admit(names.capacity()-keys.size(),sizeof(SendableFieldName));
      for(const auto key:keys) {
        budget.Step();auto text=Take<std::u16string>(abc::ReadStringEntity(file,header,key,{budget.Bytes()}));
        budget.Step(text.size());budget.Admit(text.capacity()+1,sizeof(char16_t));names.push_back({key,std::move(text)});
      }
      auto original=std::allocate_shared<IndexedSendableLiteral>(IndexAllocator<IndexedSendableLiteral>{budget,&result.allocated_bytes_},
          IndexedSendableLiteral{reference.literal,std::move(members),std::move(fields),std::move(names),field_failure,field_mask});
      result.sendable_.push_back(std::move(original));
    }
    std::sort(result.open_creators_.begin(), result.open_creators_.end(), [&](auto a, auto b) {
      budget.Step(); return a < b;
    });
    budget.Step(result.open_creators_.size());
    result.open_creators_.erase(std::unique(result.open_creators_.begin(), result.open_creators_.end()),
        result.open_creators_.end());
    result.allocated_bytes_ += result.sites_.capacity()*sizeof(ClassMethodSite) +
        result.sendable_.capacity()*sizeof(decltype(result.sendable_)::value_type) +
        (result.sendable_creators_.capacity() + result.open_creators_.capacity()) * sizeof(abc::EntityOffset);
    for (const auto& literal : result.sendable_) {
      result.allocated_bytes_ +=
          literal->members.properties.capacity()*sizeof(abc::ClassProperty) + literal->fields.fields.capacity()*sizeof(abc::SendableField) +
          literal->field_names.capacity()*sizeof(SendableFieldName);
      for(const auto& name:literal->field_names)result.allocated_bytes_+=(name.text.capacity()+1)*sizeof(char16_t);
    }
    result.work_ = allowance.work - budget.Work();
    return result;
  } catch (const ClassSiteFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return ClassSiteFailure{ClassSiteError::kResourceLimit};
  } catch (const std::length_error&) { return ClassSiteFailure{ClassSiteError::kResourceLimit}; }
}
}  // namespace abcd::analysis
