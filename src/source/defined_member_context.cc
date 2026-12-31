// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_tree_context.h"
#include "creation_tree_context.h"
#include "function_file.h"
#include "element_name.h"
#include "environment_cleanup.h"
#include "abcd/abc/string_entity.h"
#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <type_traits>
namespace abcd::source {
std::optional<ClassContextError> ValidateClassAccessorSignature(
    const CreationTreeContext& context, abc::ClassMethodKind kind) {
  // Native accessor syntax has a synchronous callable and fixed arity.
  if (const auto arity = ClassAccessorArity(kind)) {
    if (context.Callable() != CallableKind::kMethod) return ClassContextError::kKind;
    if (context.Frame().parameters != *arity || context.Site().creation.length.value > *arity)
      return ClassContextError::kSignature;
  }
  return {};
}

bool IsDefinedClassMemberName(std::u16string_view name, const CreationTreeContext& context,
    abc::ClassPlacement placement) {
  // Named own stores preserve method names. Accessors refine the kind whose
  // NameGetter adds get/set. Both require the method name to match the key.
  return name == context.Name() && !IsElementName(name) && name != u"constructor" &&
      (placement == abc::ClassPlacement::kPrototype ||
       (name != u"prototype" && name != u"name" && name != u"length"));
}

std::optional<ClassTreeContext> ClassTreeContext::ResolvePrivateMember(
    const CreationTreeContext& context, const PrivateMemberCreation& member,
    std::optional<std::u16string> name) {
  constexpr auto placement = abc::ClassPlacement::kPrototype;
  if (context.Site().pc != member.creation || ValidateClassAccessorSignature(context, member.kind))
    return std::nullopt;
  const bool computed = std::holds_alternative<ComputedPrivateMemberKey>(member.key);
  if (computed ? name.has_value() :
      !std::holds_alternative<abc::PoolIndex>(member.key) || !name || !IsDefinedClassMemberName(*name, context, placement))
    return std::nullopt;
  ClassTreeContext result;
  result.identity_ = context.Identity();
  result.position_ = context.Position();
  result.frame_ = context.Frame();
  if (name) result.name_ = std::move(*name);
  result.callable_ = context.Callable();
  result.site_ = ClassDefinedMember{context.Site(),
      PrivateMemberInstallation{member.class_site, computed ? std::optional{member.installation} : std::nullopt},
      placement, member.kind, {}};
  return result;
}

std::variant<std::u16string, ClassContextFailure> ReadClassMemberKey(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, abc::EntityOffset creator,
    abc::PoolIndex key) {
  const auto reference = abc::ResolvePoolReference(file,header,index,creator,key,abc::PoolEntityKind::kString);
  if (const auto* error = std::get_if<abc::MetadataError>(&reference)) return ClassContextFailure{*error};
  auto decoded = abc::ReadStringEntity(file,header,std::get<abc::PoolReference>(reference).offset);
  if (const auto* error = std::get_if<abc::MetadataError>(&decoded)) return ClassContextFailure{*error};
  auto& name = std::get<std::u16string>(decoded);
  return std::move(name);
}

std::variant<ClassTreeContext, ClassContextFailure>
ClassTreeContext::ResolveDefinedMember(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions, ClassCreator creator,
    analysis::OpId definition, abc::ClassMethodKind kind,
    RouteInputIdentity identity, FamilySourceDestination destination) {
  using Error = ClassContextError;
  const auto fail = [](Error error) { return ClassContextFailure{error}; };
  try {
    if (kind != abc::ClassMethodKind::kGetter && kind != abc::ClassMethodKind::kSetter && kind != abc::ClassMethodKind::kOrdinary) return fail(Error::kKind);
    if (identity != creator.Identity()) return fail(Error::kProfile);
    const auto& graph = creator.Graph();
    // Normal or phased creator: the creator's own installation inventory.
    if (creator.Normal() && creator.Normal()->values.definitions.revision != graph.revision) return fail(Error::kSite);
    const auto inventory = creator.Definitions();
    const auto found = std::lower_bound(inventory.begin(), inventory.end(), definition,
        [&](const auto& site, auto id) { return site.definition < id; });
    if (found == inventory.end() || found->definition != definition) return fail(Error::kSite);
    const auto* named_key = std::get_if<abc::PoolIndex>(&found->key);
    const auto* computed_key = std::get_if<ComputedMemberKey>(&found->key);
    if (computed_key) {
      if (computed_key->use.value >= graph.uses.size()) return fail(Error::kComputedKey);
      const auto& key = graph.uses[computed_key->use.value];
      if (key.owner != decltype(key.owner){definition} || key.role != analysis::OperandRole::kKey ||
          key.purpose != analysis::ReadPurpose::kOperand || key.life != analysis::ValueLife::kLive)
        return fail(Error::kComputedKey);
    }
    const auto method_id = found->Method(kind);
    if (!method_id || method_id->value >= graph.ops.size() || definition.value >= graph.ops.size()) return fail(Error::kSite);
    const auto& operation = graph.ops[method_id->value];
    const auto* method = std::get_if<analysis::ValueFunctionCreation>(&operation.operation);
    if (!method || operation.origin.value >= graph.origins.size()) return fail(Error::kSite);
    const auto& origin = graph.origins[operation.origin.value];
    if (origin.site.value >= graph.input.sites.size() ||
        graph.input.sites[origin.site.value] != *method_id ||
        origin.site.value >= creator.Instructions().size())
      return fail(Error::kSite);
    const auto& original = creator.Instructions()[origin.site.value];
    const auto* creation = std::get_if<analysis::FunctionCreation>(&original.operation);
    if (!creation || original.pc != origin.pc || creation->method != method->method ||
        creation->kind != method->kind || creation->home_object != method->home_object ||
        creation->length.value != method->length || creation->cache_slot != method->cache_slot) return fail(Error::kSite);
    const auto target =
        abc::ResolvePoolReference(file, header, index, creator.Method(),
                                  method->method, abc::PoolEntityKind::kMethod);
    if (const auto* error = std::get_if<abc::MetadataError>(&target)) return ClassContextFailure{*error};
    // The occurrence index names the original PC (phased bodies may be
    // normalized; working and original coordinates then differ).
    const auto occurrence =
        functions.FindOccurrence(std::get<abc::PoolReference>(target).offset,
                                 creator.Method(), origin.original.value_or(origin.pc));
    if (!occurrence) return fail(Error::kSite);
    auto resolved = CreationTreeContext::Resolve(file, header, index, lookup, roles, functions,
        *occurrence, identity, CreationContextMode::kMethodBody);
    if (const auto* error = std::get_if<CreationContextFailure>(&resolved)) {
      return std::visit([&](const auto& nested) -> ClassContextFailure {
        if constexpr (std::is_same_v<std::decay_t<decltype(nested)>, CreationContextError>) {
          if (nested == CreationContextError::kResourceLimit) return fail(Error::kResourceLimit);
          if (nested == CreationContextError::kWorkLimit) return fail(Error::kWorkLimit);
          return fail(Error::kSite);
        } else return ClassContextFailure{nested};
      }, error->error);
    }
    const auto& context = std::get<CreationTreeContext>(resolved);

    if (const auto error = ValidateClassAccessorSignature(context,kind)) return fail(*error);
    const auto read = [&](abc::PoolIndex key) -> std::u16string {
      auto decoded = ReadClassMemberKey(file,header,index,creator.Method(),key);
      if (const auto* error = std::get_if<ClassContextFailure>(&decoded)) throw *error;
      return std::get<std::u16string>(std::move(decoded));
    };
    if (found->creation.value >= graph.ops.size() || graph.ops[found->creation.value].origin.value >= graph.origins.size())
      return fail(Error::kSite);
    const auto& class_origin = graph.origins[graph.ops[found->creation.value].origin.value];
    LiveClassMember live{definition, class_origin.original.value_or(class_origin.pc), {}};
    std::optional<abc::PoolIndex> prototype_key;
    if (found->prototype) {
      if (found->prototype->value >= graph.ops.size()) return fail(Error::kSite);
      const auto* prototype = std::get_if<analysis::ValueNamedRead>(&graph.ops[found->prototype->value].operation);
      if (!prototype || prototype->lookup != analysis::PropertyLookup::kObject || read(prototype->name) != u"prototype") return fail(Error::kName);
      prototype_key = prototype->name;
    }
    if (const auto* proof = creator.PrivateProof()) {
      const auto& event = graph.ops[definition.value];
      if (event.origin.value >= graph.origins.size()) return fail(Error::kSite);
      const auto& installed = graph.origins[event.origin.value];
      const auto matches = proof->PrivateMemberInstallationAt(live.class_site,
          prototype_key, context.Site().pc, installed.original.value_or(installed.pc), kind);
      // Identical placements with competing capture depths are not one
      // recoverable class scope. The original phase proof owns this depth.
      if (matches.size() == 1) live.private_depth = matches.front().class_depth;
    }
    const auto placement = found->prototype ? abc::ClassPlacement::kPrototype : abc::ClassPlacement::kStatic;
    std::u16string name;
    if (named_key) {
      name = read(*named_key);
      if (!IsDefinedClassMemberName(name, context, placement)) {
        const auto* owner = std::get_if<analysis::ValueClassCreation>(
            &graph.ops[found->creation.value].operation);
        if (!owner || owner->kind != abc::ClassKind::kOrdinary ||
            (placement != abc::ClassPlacement::kPrototype && kind != abc::ClassMethodKind::kOrdinary) ||
            !CanApproximateMethodName(name, context.Name(), placement, identity.contract, destination))
          return fail(Error::kName);
      }
    }
    if (file.CheckReadConsistency()) return ClassContextFailure{abc::MetadataError::kFileChanged};
    ClassTreeContext result;
    result.identity_ = identity; result.position_ = context.Position(); result.frame_ = context.Frame();
    if (named_key && name != context.Name()) result.spelling_ = Spelling::kApproximate;
    result.name_ = std::move(name); result.callable_ = context.Callable();
    result.site_ = ClassDefinedMember{context.Site(), live, placement, kind,
        computed_key ? std::optional{computed_key->use} : std::nullopt};
    return result;
  } catch (const ClassContextFailure& failure) { return failure; }
    catch (const std::bad_alloc&) { return fail(Error::kResourceLimit); }
    catch (const std::length_error&) { return fail(Error::kResourceLimit); }
}
}
