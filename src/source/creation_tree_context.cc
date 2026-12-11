// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "creation_tree_context.h"
#include "concurrent_context.h"
#include "abcd/abc/profile_capabilities.h"

#include <new>
#include <stdexcept>

#include "runtime_name.h"

namespace abcd::source {
namespace {
using Error = CreationContextError;
void Require(bool condition, Error error) { if (!condition) throw CreationContextFailure{error}; }
}
std::variant<CreationTreeContext, CreationContextFailure> CreationTreeContext::Resolve(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
    analysis::FunctionSiteId site, RouteInputIdentity identity, analysis::SemanticBudget budget,
    CreationContextMode mode) {
  try {
    Require(abc::HasPinnedRuntimeSemantics(header.profile), Error::kProfile);
    Require(IsSourceContract(identity.contract) && identity.profile == header.profile && identity.abc_version == header.version &&
        identity.file_size == header.file_size, Error::kProfile);
    if (file.Size() != header.file_size || file.CheckReadConsistency())
      return CreationContextFailure{abc::MetadataError::kFileChanged};
    const auto* occurrence = sites.At(site);
    Require(occurrence != nullptr, Error::kSite);
    const auto position = lookup.Find(occurrence->target);
    const auto caller = lookup.Find(occurrence->creator);
    Require(position && caller && position->value < index.methods.size() && caller->value < index.methods.size() &&
        index.methods[position->value].offset == occurrence->target &&
        occurrence->resolved.position == *position, Error::kSite);
    const auto& method = index.methods[position->value];
    Require(method.code.has_value() && method.owner_offset == index.methods[caller->value].owner_offset, Error::kSite);
    const auto& creation = occurrence->creation;
    const bool literal = occurrence->property != analysis::kNoLiteralProperty;
    Require(literal == (mode == CreationContextMode::kObjectMethod) &&
        literal == occurrence->object_literal.has_value(), Error::kKind);
    // Shared MethodLiteral kinds can be refined by class materialization.
    // Require an unambiguous non-class role for ordinary, arrow and async targets.
    // A literal method's single recorded literal role must match its own tag:
    // v7 DefineMethodInLiteral installs the tag's kind only on a NONE literal.
    if (!literal) Require(roles.At(*position) == analysis::MethodRole::kUnseen, Error::kRole);
    else Require(roles.At(*position) == (occurrence->tag == abc::LiteralTag::kMethod
        ? analysis::MethodRole::kOrdinary : occurrence->tag == abc::LiteralTag::kGeneratorMethod
        ? analysis::MethodRole::kGenerator : analysis::MethodRole::kConflict), Error::kRole);
    if (occurrence->resolved.attributes.sendable) {
      const auto kind = occurrence->resolved.attributes.kind;
      Require(mode == CreationContextMode::kFunction &&
          creation.kind == analysis::CreationKind::kFunction &&
          (kind == abc::FunctionKind::kBaseConstructor || kind == abc::FunctionKind::kAsync) &&
          SendableOutput(identity.contract) == SendableOutputPolicy::kArkDirectiveV1, Error::kKind);
    }
    std::optional<ConcurrentMetadata> concurrent;
    if (occurrence->resolved.attributes.kind == abc::FunctionKind::kConcurrent) {
      auto read=ReadConcurrentCreation(file,header,index,method,*occurrence,site,budget);
      if(const auto* failure=std::get_if<ConcurrentFailure>(&read)) {
        const auto kind=failure->kind==ConcurrentError::kResourceLimit?Error::kResourceLimit:
            failure->kind==ConcurrentError::kWorkLimit?Error::kWorkLimit:Error::kKind;
        return CreationContextFailure{kind,*failure};
      }
      concurrent.emplace(std::get<ConcurrentMetadata>(std::move(read)));
      auto fail=[&](ConcurrentError kind,std::optional<abc::CodeOffset> pc={}) {
        auto evidence=concurrent->location;evidence.kind=kind;evidence.pc=pc;evidence.working_pc=pc;
        return CreationContextFailure{Error::kKind,evidence};
      };
      if(ConcurrentOutput(identity.contract)!=ConcurrentOutputPolicy::kArkDirectiveV1)
        return fail(ConcurrentError::kOutputPolicy);
      if(!concurrent->requests.present)return fail(ConcurrentError::kAnnotationPresence);
      Require(concurrent->allocated_bytes<=budget.bytes && concurrent->work<=budget.work,Error::kResourceLimit);
      auto body=abc::DecodeMethodBody(file,header.profile,*method.code,{budget.bytes-concurrent->allocated_bytes});
      if(const auto* error=std::get_if<abc::BodyFailure>(&body))return CreationContextFailure{error->kind==abc::BodyError::kResourceLimit?Error::kResourceLimit:Error::kKind,concurrent->location};
      const auto& decoded=std::get<abc::MethodBody>(body);
      Require(decoded.instructions.size()<=budget.work-concurrent->work,Error::kWorkLimit);
      concurrent->work+=decoded.instructions.size();
      for(const auto& instruction:decoded.instructions) {
        auto lifted=analysis::LiftSemanticInstruction(instruction,header.profile,method.code->registers+std::uint64_t(method.code->arguments));
        const auto* semantic=std::get_if<analysis::SemanticInstruction>(&lifted);
        if(semantic&&std::holds_alternative<analysis::AsyncEnter>(semantic->operation))
          concurrent->asynchronous = true;
      }
    }
    CallableKind callable;
    if (mode == CreationContextMode::kObjectMethod) {
      Require(!concurrent,Error::kKind);
      // v7 CreateJSFunctionInLiteral: NORMAL (tag METHOD on a NONE literal)
      // uses the no-prototype function class; a recorded ASYNC_FUNCTION kind
      // wins. Both match native method-definition shorthand. Async generator
      // methods have no callable form here and stay refused.
      Require(creation.kind == analysis::CreationKind::kMethod &&
          creation.home_object == analysis::HomeObjectInput::kLiteralObject, Error::kKind);
      const auto kind = occurrence->resolved.attributes.kind;
      if (occurrence->tag == abc::LiteralTag::kMethod && kind == abc::FunctionKind::kNone)
        callable = CallableKind::kMethod;
      else if (occurrence->tag == abc::LiteralTag::kMethod && kind == abc::FunctionKind::kAsync)
        callable = CallableKind::kAsyncMethod;
      else if (occurrence->tag == abc::LiteralTag::kGeneratorMethod &&
               (kind == abc::FunctionKind::kNone || kind == abc::FunctionKind::kGenerator))
        callable = CallableKind::kGeneratorMethod;
      else throw CreationContextFailure{Error::kKind};
    } else if (mode == CreationContextMode::kMethodBody) {
      Require(!concurrent,Error::kKind);
      // OH7 ObjectFactory::NewJSFunctionForDefineMethod selects the callable
      // class from FunctionKind and preserves the accumulator home. Keep native
      // generator methods on the common generator body and member route.
      // This enables common body analysis only; it does not authorize emitting
      // an ordinary function or replacing a home-object/super relationship.
      Require(creation.kind == analysis::CreationKind::kMethod &&
          creation.home_object == analysis::HomeObjectInput::kAccumulator, Error::kKind);
      switch (occurrence->resolved.attributes.kind) {
        case abc::FunctionKind::kNone: callable = CallableKind::kMethod; break;
        case abc::FunctionKind::kAsync: callable = CallableKind::kAsyncMethod; break;
        case abc::FunctionKind::kGenerator: callable = CallableKind::kGeneratorMethod; break;
        default: throw CreationContextFailure{Error::kKind};
      }
    } else {
      Require(mode == CreationContextMode::kFunction && creation.kind == analysis::CreationKind::kFunction &&
          creation.home_object == analysis::HomeObjectInput::kCurrentFunction, Error::kKind);
      switch (occurrence->resolved.attributes.kind) {
      case abc::FunctionKind::kBaseConstructor: callable = CallableKind::kFunction; break;
      case abc::FunctionKind::kConcurrent:
        callable = concurrent->asynchronous ? CallableKind::kAsyncFunction : CallableKind::kFunction; break;
      case abc::FunctionKind::kArrow: callable = CallableKind::kArrow; break;
      case abc::FunctionKind::kAsync: callable = CallableKind::kAsyncFunction; break;
      // OH7 PandaGen::SetFunctionKind emits ASYNC_NC_FUNCTION for async arrows.
      // Keep lexical receiver semantics; ordinary async function syntax differs.
      case abc::FunctionKind::kAsyncArrow: callable = CallableKind::kAsyncArrow; break;
      case abc::FunctionKind::kGenerator: callable = CallableKind::kGenerator; break;
      case abc::FunctionKind::kAsyncGenerator: callable = CallableKind::kAsyncGenerator; break;
      case abc::FunctionKind::kNone:
      default: throw CreationContextFailure{Error::kKind};
      }
    }
    const auto name = RuntimeName(method);
    Require(name.has_value(), Error::kName);
    Require(method.name.size() < budget.work, Error::kWorkLimit);
    Require(sizeof(CreationTreeContext) <= budget.bytes, Error::kResourceLimit);
    auto bytes = budget.bytes - sizeof(CreationTreeContext);
    if(concurrent){Require(concurrent->allocated_bytes<=bytes,Error::kResourceLimit);bytes-=concurrent->allocated_bytes;Require(concurrent->work<=budget.work,Error::kWorkLimit);budget.work-=concurrent->work;}
    Require(name->size() < bytes / sizeof(char16_t), Error::kResourceLimit);
    CreationTreeContext result;
    result.name_.assign(name->begin(), name->end());
    Require(result.name_.capacity() < bytes / sizeof(char16_t), Error::kResourceLimit);
    bytes -= (result.name_.capacity() + 1) * sizeof(char16_t);
    const auto call = abc::ReadCallType(file, header, index, method.annotations, {bytes});
    if (const auto* error = std::get_if<abc::MetadataError>(&call)) return CreationContextFailure{*error};
    const auto frame = abc::BuildFrameLayout(method.code->registers, method.code->arguments,
        abc::DecodeCallFlags(std::get<abc::CallType>(call).value));
    if (const auto* error = std::get_if<abc::FrameError>(&frame)) return CreationContextFailure{*error};
    result.frame_ = std::get<abc::FrameLayout>(frame);
    Require(result.frame_.parameters >= creation.length.value, Error::kSignature);
    if (file.CheckReadConsistency()) return CreationContextFailure{abc::MetadataError::kFileChanged};
    result.identity_ = identity; result.site_ = *occurrence;
    result.callable_ = callable; result.work_ = method.name.size() + 1 + (concurrent?concurrent->work:0);
    result.concurrent_=std::move(concurrent);
    return result;
  } catch (const CreationContextFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return CreationContextFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return CreationContextFailure{Error::kResourceLimit}; }
}
}  // namespace abcd::source
