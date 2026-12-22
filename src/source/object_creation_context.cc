// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>

#include "abcd/abc/string_entity.h"
#include "creation_tree_context.h"
#include "member_key.h"
#include "phased_function_file.h"

namespace abcd::source {
std::variant<ObjectCreationContexts, CreationContextFailure>
CreationTreeContext::ResolveObjectMembers(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions, ClassCreator creator,
    std::span<const MemberDefinitionSite> definitions,
    RouteInputIdentity identity) {
  using Error = CreationContextError;
  try {
    const auto require = [](bool ok, Error error = Error::kSite) {
      if (!ok) throw CreationContextFailure{error};
    };
    require(creator && creator.Identity() == identity, Error::kProfile);
    const auto& graph = creator.Graph();
    const auto* phased = creator.Phase();
    const auto guarded = phased ? std::span<const analysis::GuardedRead>{phased->GuardedReads().reads}
                                : std::span<const analysis::GuardedRead>{};
    auto projected = ProjectObjectDefinitions(graph, definitions, guarded);
    if (const auto* error = std::get_if<MemberDefinitionError>(&projected)) {
      if (*error == MemberDefinitionError::kResourceLimit)
        throw CreationContextFailure{Error::kResourceLimit};
      if (*error == MemberDefinitionError::kWorkLimit)
        throw CreationContextFailure{Error::kWorkLimit};
      throw CreationContextFailure{Error::kSite};
    }
    const auto& projection = std::get<MemberDefinitionProjection>(projected);
    struct Key {
      abc::PoolIndex slot;
      std::u16string name;
    };
    std::vector<Key> keys;
    keys.reserve(definitions.size());
    for (const auto& site : definitions) {
      if (const auto* named = std::get_if<abc::PoolIndex>(&site.key)) keys.push_back({*named, {}});
    }
    std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
      return a.slot < b.slot;
    });
    keys.erase(std::unique(keys.begin(), keys.end(),
                           [&](const auto& a, const auto& b) {
                             return a.slot == b.slot;
                           }),
               keys.end());
    for (auto& key : keys) {
      const auto reference =
          abc::ResolvePoolReference(file, header, index, creator.Method(),
                                    key.slot, abc::PoolEntityKind::kString);
      if (const auto* error = std::get_if<abc::MetadataError>(&reference))
        throw CreationContextFailure{*error};
      auto decoded = abc::ReadStringEntity(
          file, header, std::get<abc::PoolReference>(reference).offset);
      if (const auto* error = std::get_if<abc::MetadataError>(&decoded))
        throw CreationContextFailure{*error};
      key.name = std::get<std::u16string>(std::move(decoded));
    }
    std::size_t count = 0;
    for (const auto& site : definitions)
      for (const auto& member : site.Methods()) {
        if (member.operation) ++count;
      }
    ObjectCreationContexts result;
    result.revision = graph.revision;
    result.members.reserve(count);
    for (const auto& site : definitions) {
      const auto* slot = std::get_if<abc::PoolIndex>(&site.key);
      const auto key = slot ? std::lower_bound(keys.begin(), keys.end(), *slot,
          [&](const auto& key, auto slot) { return key.slot < slot; }) : keys.end();
      require(slot ? key != keys.end() && key->slot == *slot :
          ComputedFunctionNames(identity.contract));
      for (const auto& member : site.Methods()) {
        if (!member.operation) continue;
        const auto id = *member.operation;
        require(id.value < graph.ops.size() &&
                projection.owners[id.value] == site.creation);
        const auto& op = graph.ops[id.value];
        const auto* value =
            std::get_if<analysis::ValueFunctionCreation>(&op.operation);
        require(value && op.origin.value < graph.origins.size());
        const auto& origin = graph.origins[op.origin.value];
        require(origin.site.value < graph.input.sites.size() &&
                graph.input.sites[origin.site.value] == id &&
                origin.site.value < creator.Instructions().size());
        const auto& original = creator.Instructions()[origin.site.value];
        const auto* creation =
            std::get_if<analysis::FunctionCreation>(&original.operation);
        require(creation && original.pc == origin.pc &&
                creation->method == value->method &&
                creation->kind == value->kind &&
                creation->home_object == value->home_object &&
                creation->length.value == value->length &&
                creation->cache_slot == value->cache_slot);
        const auto target = abc::ResolvePoolReference(
            file, header, index, creator.Method(), value->method,
            abc::PoolEntityKind::kMethod);
        if (const auto* error = std::get_if<abc::MetadataError>(&target))
          throw CreationContextFailure{*error};
        const auto occurrence = functions.FindOccurrence(
            std::get<abc::PoolReference>(target).offset, creator.Method(),
            origin.original.value_or(origin.pc));
        require(occurrence.has_value());
        auto resolved =
            Resolve(file, header, index, lookup, roles, functions, *occurrence,
                    identity, CreationContextMode::kMethodBody);
        if (const auto* error = std::get_if<CreationContextFailure>(&resolved))
          return *error;
        auto context = std::get<CreationTreeContext>(std::move(resolved));
        if (slot) {
          // Quoted literal accessors can have an anonymous method entity.
          // The installation still supplies the exact property key. Keep
          // the empty runtime name as evidence for the source destination.
          const bool anonymous_accessor = identity.contract == SourceContract::kLanguageSourceV10 &&
              (member.kind == abc::ClassMethodKind::kGetter || member.kind == abc::ClassMethodKind::kSetter) &&
              context.Name().empty() && ClassifyMemberKey(key->name) == MemberKeySyntax::kQuoted;
          require(context.Name() == key->name || anonymous_accessor, Error::kName);
        }
        std::u16string_view prefix;
        switch (member.kind) {
          case abc::ClassMethodKind::kOrdinary:
            break;
          case abc::ClassMethodKind::kGetter:
          case abc::ClassMethodKind::kSetter: {
            require(context.Callable() == CallableKind::kMethod, Error::kKind);
            const auto parameters =
                member.kind == abc::ClassMethodKind::kGetter ? 0U : 1U;
            require(context.Frame().parameters == parameters,
                    Error::kSignature);
            // Pinned OH7 JSFunction::NameGetter returns an empty name BEFORE
            // consulting the accessor kind. Never fabricate "get " for it.
            if (!context.Name().empty())
              prefix = member.kind == abc::ClassMethodKind::kGetter ? u"get "
                                                                    : u"set ";
            break;
          }
          case abc::ClassMethodKind::kGenerator:
          case abc::ClassMethodKind::kAsyncGenerator:
            throw CreationContextFailure{Error::kKind};
        }
        if (!prefix.empty()) {
          require(
              prefix.size() <= context.name_.max_size() - context.name_.size(),
              Error::kResourceLimit);
          std::u16string name(prefix);
          name += context.name_;
          context.name_ = std::move(name);
        }
        context.object_ =
            ObjectDefinedMember{graph.revision,  site.creation, id,
                                site.definition, site.key,     member.kind};
        result.members.push_back({id, std::move(context)});
      }
    }
    std::sort(result.members.begin(), result.members.end(),
              [&](const auto& a, const auto& b) {
                return a.creation < b.creation;
              });
    for (std::size_t i = 1; i < result.members.size(); ++i) {
      require(result.members[i - 1].creation != result.members[i].creation);
    }
    if (file.CheckReadConsistency())
      return CreationContextFailure{abc::MetadataError::kFileChanged};
    return result;
  } catch (const CreationContextFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return CreationContextFailure{Error::kResourceLimit};
  } catch (const std::length_error&) {
    return CreationContextFailure{Error::kResourceLimit};
  }
}
}  // namespace abcd::source
