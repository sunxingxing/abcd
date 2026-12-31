// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_tree_context.h"
#include "abcd/abc/profile_capabilities.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/abc/string_entity.h"
#include "abcd/abc/method_body.h"
#include "element_name.h"
#include "runtime_name.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::source {
namespace {
using Error = ClassContextError;
void Require(bool condition, Error error) { if (!condition) throw ClassContextFailure{error}; }
template <class T, class... Alternatives>
T Take(std::variant<Alternatives...> result) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  std::visit([](const auto& error) {
    if constexpr (!std::is_same_v<std::decay_t<decltype(error)>, T>) throw ClassContextFailure{error};
  }, result);
  throw ClassContextFailure{Error::kSite};
}
}  // namespace

std::variant<ClassTreeContext, ClassContextFailure> ClassTreeContext::Resolve(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::ClassMethodSites& sites,
    analysis::ClassSiteId site, RouteInputIdentity identity, FamilySourceDestination destination) {
  try {
    Require(abc::HasPinnedRuntimeSemantics(header.profile), Error::kProfile);
    Require(IsSourceContract(identity.contract) && identity.profile == header.profile && identity.file_size == header.file_size &&
            identity.abc_version == header.version, Error::kProfile);
    if (file.Size() != header.file_size || file.CheckReadConsistency())
      return ClassContextFailure{abc::MetadataError::kFileChanged};
    const auto* occurrence = sites.At(site);
    Require(occurrence != nullptr, Error::kSite);
    const auto position = lookup.Find(occurrence->target);
    Require(position && position->value < index.methods.size() &&
            index.methods[position->value].offset == occurrence->target, Error::kSite);
    using Role = analysis::MethodRole;
    const auto expected_role = [&] {
      switch (occurrence->kind) {
        case abc::ClassMethodKind::kOrdinary: return Role::kOrdinary;
        case abc::ClassMethodKind::kGetter: return Role::kGetter;
        case abc::ClassMethodKind::kSetter: return Role::kSetter;
        case abc::ClassMethodKind::kGenerator: return Role::kGenerator;
        case abc::ClassMethodKind::kAsyncGenerator: return Role::kAsyncGenerator;
      }
      throw ClassContextFailure{Error::kKind};
    }();
    Require(roles.At(*position) == expected_role, Error::kRole);
    const auto& method = index.methods[position->value];
    Require(method.code.has_value(), Error::kSite);
    const auto attributes = Take<abc::MethodAttributes>(abc::DecodeMethodAttributes(method.access_flags, header.profile));
    // OpenHarmony-v7.0-Release LiteralDataExtractor::DefineFunctionTemplate
    // refines NONE using the class-buffer tag. MethodRoleIndex excludes all
    // competing template/constructor roles; initial NONE alone is insufficient.
    // NONE is refined by the template tag; an explicit runtime kind is
    // preserved. Require one consistent file-wide template role before using
    // that refinement. Body normalization remains shared with non-method owners.
    const bool generator_tag = occurrence->kind == abc::ClassMethodKind::kGenerator;
    const auto arity = ClassAccessorArity(occurrence->kind);
    Require(!attributes.sendable && expected_role != Role::kAsyncGenerator &&
        (!arity || attributes.kind == abc::FunctionKind::kNone), Error::kKind);
    std::unique_ptr<ConcurrentMetadata> concurrent;
    CallableKind callable;
    switch (attributes.kind) {
      case abc::FunctionKind::kNone:
        callable = generator_tag ? CallableKind::kGeneratorMethod : CallableKind::kMethod;
        // Legacy class buffers can omit the async flag. ENTER only selects
        // the candidate. The phased reader must still prove the complete
        // promise, rejection handler and await protocol before emission.
        if (header.profile == abc::ProfileId::kDynamic9 && !generator_tag && !arity &&
            occurrence->creation.kind == abc::ClassKind::kOrdinary) {
          auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code);
          const auto* body = std::get_if<abc::MethodBody>(&decoded);
          if (body && std::ranges::any_of(body->instructions, [](const auto& instruction) {
                return instruction.decoded.opcode == abc::Opcode::kASYNCFUNCTIONENTER;
              })) callable = CallableKind::kAsyncMethod;
        }
        break;
      case abc::FunctionKind::kAsync:
        Require(!generator_tag, Error::kKind);
        callable = CallableKind::kAsyncMethod;
        break;
      case abc::FunctionKind::kAsyncGenerator: {
        // The ordinary buffer supplies the class home and name. A matching
        // generator entry only selects the coroutine reader. It must still
        // prove the async resume, yield and completion protocol.
        Require(expected_role == Role::kOrdinary &&
            occurrence->creation.kind == abc::ClassKind::kOrdinary, Error::kKind);
        const auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code);
        const auto* body = std::get_if<abc::MethodBody>(&decoded);
        Require(body && std::ranges::any_of(body->instructions, [](const auto& site) {
          return site.decoded.opcode == abc::Opcode::kCREATEASYNCGENERATOROBJ_V8;
        }), Error::kKind);
        callable = CallableKind::kAsyncGenerator;
        break;
      }
      case abc::FunctionKind::kGenerator:
        callable = CallableKind::kGeneratorMethod;
        break;
      case abc::FunctionKind::kConcurrent: {
        Require(occurrence->kind == abc::ClassMethodKind::kOrdinary &&
            occurrence->creation.kind == abc::ClassKind::kOrdinary, Error::kKind);
        ConcurrentFailure location;
        location.creator = occurrence->creator;
        location.creation_pc = occurrence->pc;
        location.occurrence = site;
        auto read = ReadConcurrentMetadata(file, header, index, method, location);
        if (const auto* failure = std::get_if<ConcurrentFailure>(&read)) return ClassContextFailure{*failure};
        auto& metadata = std::get<ConcurrentMetadata>(read);
        if (const auto failure = CompleteConcurrentMetadata(file, header, method, identity.contract, metadata))
          return ClassContextFailure{*failure};
        // The class buffer still owns installation and the home object. The
        // same body evidence as a concurrent function distinguishes async.
        callable = metadata.asynchronous ? CallableKind::kAsyncMethod : CallableKind::kMethod;
        concurrent = std::make_unique<ConcurrentMetadata>(std::move(metadata));
        break;
      }
      default: throw ClassContextFailure{Error::kKind};
    }
    const auto* key = std::get_if<abc::EntityOffset>(&occurrence->key.value);
    Require(occurrence->key.tag == abc::LiteralTag::kString && key, Error::kName);
    auto name = Take<std::u16string>(abc::ReadStringEntity(file, header, *key));
    const auto runtime_name = SourceMethodName(file, header, method);
    Require(runtime_name && !IsElementName(name), Error::kName);
    // In the pinned Ark frontend Helpers::GetName supplies a method name for
    // an identifier key. A quoted, noncomputed key creates a template with an
    // empty name; ClassHelper installs the template under the buffer key.
    const bool ark_literal = occurrence->creation.kind == abc::ClassKind::kOrdinary &&
        !name.empty() && runtime_name->empty() &&
        identity.contract == SourceContract::kLanguageSourceV10 && IsModuleFamilyDestination(destination);
    const bool approximate = !ark_literal && name != *runtime_name;
    if (approximate) {
      Require(occurrence->creation.kind == abc::ClassKind::kOrdinary &&
              CanApproximateMethodName(name, *runtime_name, occurrence->placement,
                  identity.contract, destination), Error::kName);
    }
    // Pinned class-layout special properties are not ordinary member syntax.
    Require(occurrence->placement == abc::ClassPlacement::kPrototype
        ? name != u"constructor" : name != u"name" && name != u"length" && name != u"prototype", Error::kName);
    const auto call = Take<abc::CallType>(abc::ReadCallType(file, header, index, method.annotations));
    const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(
        method.code->registers, method.code->arguments, abc::DecodeCallFlags(call.value)));
    // A shorter encoded length requires independently proved native defaults
    // in VerifiedFunction; metadata alone does not authorize their emission.
    Require(frame.parameters >= occurrence->length, Error::kSignature);
    Require(!arity || (frame.parameters == *arity && occurrence->length == *arity), Error::kSignature);
    if (file.CheckReadConsistency()) return ClassContextFailure{abc::MetadataError::kFileChanged};
    ClassTreeContext result;
    result.identity_ = identity;
    result.site_ = *occurrence;
    result.occurrence_ = site;
    result.position_ = *position;
    result.frame_ = frame;
    result.callable_ = callable;
    result.concurrent_ = std::move(concurrent);
    result.name_ = std::move(name);
    if (ark_literal) result.spelling_ = Spelling::kQuoted;
    if (approximate) result.spelling_ = Spelling::kApproximate;
    return result;
  } catch (const ClassContextFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return ClassContextFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return ClassContextFailure{Error::kResourceLimit}; }
}
// The buffer or named own store proves the property key independently of
// the callable name. Native syntax keeps the original home and installation;
// it also derives .name from the key, which must be reported at emission.
bool ClassTreeContext::CanApproximateMethodName(std::u16string_view key, std::u16string_view runtime,
    abc::ClassPlacement placement, SourceContract contract, FamilySourceDestination destination) {
  const bool ordinary = placement == abc::ClassPlacement::kPrototype ||
      (placement == abc::ClassPlacement::kStatic && key != u"name" && key != u"length" && key != u"prototype");
  return ordinary && contract == SourceContract::kLanguageSourceV10 &&
      IsModuleFamilyDestination(destination) && key != u"constructor" &&
      IsSourceIdentifier(key) && IsSourceIdentifier(runtime);
}
}  // namespace abcd::source
