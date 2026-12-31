// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "stable_frame_children.h"

#include <memory>
#include <new>
#include <set>
#include <stdexcept>

#include "../analysis/semantic_operation.h"
#include "abcd/abc/method_target.h"
#include "abcd/abc/string_entity.h"
#include "abcd/corpus/abc_file.h"
#include "object_buffer.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Result = std::variant<bool, abc::MetadataError, abc::BodyFailure>;
using Error = abc::MetadataError;

bool NoFrameObservation(const SemanticOperation& op) {
  return IsSemanticOperation<NoOperation>(op) || IsSemanticOperation<ScalarAssignment>(op) ||
      IsSemanticOperation<NamedRead>(op) || IsSemanticOperation<NamedWrite>(op) ||
      IsSemanticOperation<OwnWrite>(op) || IsSemanticOperation<ModuleLoad>(op) ||
      IsSemanticOperation<HoleGuard>(op) || IsSemanticOperation<BranchOperation>(op) ||
      IsSemanticOperation<JumpOperation>(op) || IsSemanticOperation<ReturnOperation>(op) ||
      IsSemanticOperation<StringLoad>(op) || IsSemanticOperation<OrdinaryCall>(op) ||
      IsSemanticOperation<ReceiverCall>(op) || IsSemanticOperation<EmptyObjectCreation>(op) ||
      IsSemanticOperation<ThrowOperation>(op);
}

Result DataOnly(const MethodConstants& constants, const BufferedObjectCreation& creation, abc::CodeOffset pc) {
  auto data = ReadObjectBuffer(creation, pc, constants, ObjectBufferMode::kData);
  const auto* failure = std::get_if<BodyEmitFailure>(&data);
  if (!failure) return true;
  if (failure->metadata_error) return *failure->metadata_error;
  if (failure->kind == BodyEmitError::kResourceLimit || failure->kind == BodyEmitError::kWorkLimit)
    return Error::kResourceLimit;
  if (failure->literal_error) {
    if (failure->literal_error->kind == abc::LiteralError::kRead) return Error::kRead;
    if (failure->literal_error->kind == abc::LiteralError::kFileChanged) return Error::kFileChanged;
  }
  return false;
}

Result CheckBody(const MethodConstants& context, const abc::MethodInfo& method,
                 const abc::MethodBody& body, const abc::MethodLookup* children, bool async) {
  const auto frame = std::uint64_t{method.code->registers} + method.code->arguments;
  std::set<abc::MethodPosition> checked;
  std::set<abc::PoolIndex> data_literals;
  bool allocated = false, stored = false;
  bool prefix = true;
  for (const auto& site : body.instructions) {
    using Op = abc::Opcode;
    const auto opcode = site.decoded.opcode;
    // A child may suspend with its existing frame. Its async protocol is
    // checked separately by the normalizer. Scan even unreachable handlers.
    if (async && (opcode == Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8 ||
        opcode == Op::kSUSPENDGENERATOR_V8 || opcode == Op::kRESUMEGENERATOR ||
        opcode == Op::kGETRESUMEMODE)) continue;
    const auto lifted = LiftSemanticInstruction(site, context.header.profile, frame);
    if (const auto* failure = std::get_if<SemanticFailure>(&lifted)) {
      if (failure->kind == SemanticError::kResourceLimit) return Error::kResourceLimit;
      return false;
    }
    const auto& op = std::get<SemanticInstruction>(lifted).operation;
    if (site.branch_target) prefix = false;
    if (NoFrameObservation(op)) continue;
    if (async && (IsSemanticOperation<AsyncEnter>(op) || IsSemanticOperation<AsyncSettle>(op))) continue;
    if (const auto* global = std::get_if<GlobalAccess>(&op)) {
      if (global->operation != GlobalOp::kReadName) return false;
      auto ref = abc::ResolvePoolReference(context.file, context.header, context.index,
          method.offset, global->name, abc::PoolEntityKind::kString);
      if (const auto* failure = std::get_if<Error>(&ref)) return *failure;
      auto name = abc::ReadEncodedStringEntity(context.file, context.header, std::get<abc::PoolReference>(ref).offset);
      if (const auto* failure = std::get_if<Error>(&name)) return *failure;
      if (std::get<abc::EncodedStringView>(name).text == "eval") return false;
      continue;
    }
    if (const auto* object = std::get_if<BufferedObjectCreation>(&op)) {
      if (children && prefix) return false;
      if (!data_literals.insert(object->literal).second) continue;
      auto data = DataOnly(context, *object, site.offset);
      if (!std::get_if<bool>(&data) || !std::get<bool>(data)) return data;
      continue;
    }
    // The caller proves first activation from the end of the prefix.
    if (children && prefix) return false;
    if (const auto* read = std::get_if<LexicalLoad>(&op)) {
      if (read->address.depth.value || read->address.slot.value) return false;
      continue;
    }
    if (!children) return false;
    if (const auto* push = std::get_if<PushEnvironment>(&op)) {
      if (allocated || push->slots != 1 || push->scope) return false;
      allocated = true;
      continue;
    }
    if (const auto* write = std::get_if<LexicalStore>(&op)) {
      if (stored || write->address.depth.value || write->address.slot.value ||
          !std::holds_alternative<Accumulator>(write->value)) return false;
      stored = true;
      continue;
    }
    const auto* creation = std::get_if<FunctionCreation>(&op);
    if (!creation || creation->kind != CreationKind::kFunction) return false;
    auto resolved = abc::ResolveMethodTarget(context.file, context.header, context.index,
                                            *children, method.offset, creation->method);
    if (const auto* failure = std::get_if<Error>(&resolved)) return *failure;
    const auto* target = std::get_if<abc::MethodTarget>(&resolved);
    if (!target || target->attributes.sendable) return false;
    const auto& child = context.index.methods[target->position.value];
    if (child.owner_offset != method.owner_offset || child.offset == method.offset || !child.code) return false;
    const auto kind = target->attributes.kind;
    using Kind = abc::FunctionKind;
    const bool suspends = kind == Kind::kAsync || kind == Kind::kAsyncArrow;
    if (!suspends && kind != Kind::kArrow && kind != Kind::kNone && kind != Kind::kBaseConstructor) return false;
    // Only cache the raw body check, never a creation or capture identity.
    if (!checked.insert(target->position).second) continue;
    auto decoded = abc::BorrowMethodBody(context.file, context.header.profile, *child.code);
    if (const auto* failure = std::get_if<abc::BodyFailure>(&decoded)) return *failure;
    const MethodConstants local(context.file, context.header, context.index, child.offset);
    auto result = CheckBody(local, child, *std::get<std::shared_ptr<const abc::MethodBody>>(decoded), nullptr, suspends);
    if (!std::get_if<bool>(&result) || !std::get<bool>(result)) return result;
  }
  return !children || (allocated && stored);
}
}  // namespace

std::variant<bool, abc::MetadataError, abc::BodyFailure> VerifyStableFrameChildren(
    const MethodConstants& context, const abc::MethodLookup& lookup, const abc::MethodBody& body) {
  try {
    if (context.header.file_size != context.file.Size() || context.file.CheckReadConsistency()) return Error::kFileChanged;
    const auto position = lookup.Find(context.method);
    if (!position || position->value >= context.index.methods.size()) return false;
    const auto& method = context.index.methods[position->value];
    if (method.offset != context.method || !method.code) return false;
    auto result = CheckBody(context, method, body, &lookup, false);
    if (context.file.CheckReadConsistency()) return Error::kFileChanged;
    return result;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source
