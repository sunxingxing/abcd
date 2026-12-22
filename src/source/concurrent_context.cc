// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "concurrent_context.h"
#include "method_timing.h"
#include "abcd/analysis/semantic_ir.h"

#include <algorithm>
#include <bit>
namespace abcd::source {
std::variant<ConcurrentMetadata,ConcurrentFailure> ReadConcurrentCreation(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodInfo& method,
    const analysis::FunctionCreationSite& site,
    analysis::FunctionSiteId occurrence) {
  ConcurrentFailure failure;
  failure.creator = site.creator;
  failure.creation_pc = site.pc;
  failure.occurrence = occurrence;
  return ReadConcurrentMetadata(file, header, index, method, failure);
}
std::variant<ConcurrentMetadata,ConcurrentFailure> ReadConcurrentMetadata(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodInfo& method, ConcurrentFailure failure) {
  failure.method = method.offset;
  failure.record = method.owner_offset;
  // BuildMetadataIndex emits records in sorted class-offset order.
  const auto record = std::lower_bound(
      index.records.begin(), index.records.end(), method.owner_offset,
      [](const auto& r, auto owner) { return r.offset < owner; });
  if (record == index.records.end() || record->offset != method.owner_offset) {
    failure.kind = ConcurrentError::kOwner;
    return failure;
  }
  const auto parsed = abc::ReadMergedRecordAttributes(file, header, index,
                                                      *record);
  if (const auto* e = std::get_if<abc::AttributeFailure>(&parsed)) {
    failure.kind = e->metadata_error == abc::MetadataError::kResourceLimit
                       ? ConcurrentError::kResourceLimit
                       : ConcurrentError::kModule;
    failure.cause = e->kind;
    failure.metadata = e->metadata_error;
    return failure;
  }
  const auto& attrs = std::get<abc::RecordAttributes>(parsed);
  if (!attrs.module || attrs.common_js.value_or(false)) {
    failure.kind = ConcurrentError::kModule;
    return failure;
  }
  auto decoded = abc::ReadModuleInfo(
      file, header, *attrs.module, attrs.request_phases);
  if (const auto* e = std::get_if<abc::ModuleFailure>(&decoded)) {
    failure.kind = e->kind == abc::ModuleError::kResourceLimit
                       ? ConcurrentError::kResourceLimit
                       : ConcurrentError::kModule;
    failure.cause = e->kind;
    return failure;
  }
  const auto& module = std::get<abc::ModuleInfo>(decoded);
  auto requests = abc::ReadConcurrentRequests(
      file, header, index, method, record->offset, module.requests);
  if (const auto* e = std::get_if<abc::ConcurrentRequestFailure>(&requests)) {
    failure.kind = e->kind == abc::ConcurrentRequestError::kResourceLimit
                       ? ConcurrentError::kResourceLimit
                   : e->kind == abc::ConcurrentRequestError::kWorkLimit
                       ? ConcurrentError::kWorkLimit
                       : ConcurrentError::kRequests;
    failure.cause = e->kind;
    failure.metadata = e->metadata;
    failure.annotation = e->annotation;
    failure.element = e->element;
    failure.request = e->request;
    return failure;
  }
  const auto& evidence = std::get<abc::ConcurrentRequests>(requests);
  if (evidence.entries.size() > UINT32_MAX) {
    failure.kind = ConcurrentError::kResourceLimit;
    return failure;
  }
  failure.annotation = evidence.first_annotation;
  failure.annotation_present = evidence.present;
  failure.request_count = static_cast<std::uint32_t>(evidence.entries.size());
  ConcurrentMetadata result;
  result.location=failure;
  result.module=std::get<abc::ModuleInfo>(std::move(decoded));
  result.requests=std::get<abc::ConcurrentRequests>(std::move(requests));
  return result;
}
std::optional<ConcurrentFailure> CompleteConcurrentMetadata(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MethodInfo& method,
    SourceContract contract, ConcurrentMetadata& metadata) {
  auto failure = metadata.location;
  const auto fail = [&](ConcurrentError kind) { failure.kind = kind; return failure; };
  if (ConcurrentOutput(contract) != ConcurrentOutputPolicy::kArkDirectiveV1)
    return fail(ConcurrentError::kOutputPolicy);
  // An absent request annotation selects every module request. Keep it
  // distinct from an explicit empty list through directive construction.
  if (!metadata.requests.present &&
      (metadata.requests.first_annotation || !metadata.requests.entries.empty()))
    return fail(ConcurrentError::kAnnotationPresence);
  if (!method.code) return fail(ConcurrentError::kOwner);
  const auto body = abc::BorrowMethodBody(file, header.profile, *method.code);
  if (const auto* error = std::get_if<abc::BodyFailure>(&body))
    return fail(error->kind == abc::BodyError::kResourceLimit ? ConcurrentError::kResourceLimit : ConcurrentError::kPreparationGate);
  const auto& instructions = std::get<std::shared_ptr<const abc::MethodBody>>(body)->instructions;
  for (const auto& instruction : instructions) {
    const auto lifted = analysis::LiftSemanticInstruction(instruction, header.profile,
        method.code->registers + std::uint64_t(method.code->arguments));
    const auto* semantic = std::get_if<analysis::SemanticInstruction>(&lifted);
    if (semantic && std::holds_alternative<analysis::AsyncEnter>(semantic->operation))
      metadata.asynchronous = true;
  }
  return {};
}
ConcurrentFailure InspectConcurrentCreation(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index,const abc::MethodInfo& method,
    const analysis::FunctionCreationSite& site,analysis::FunctionSiteId occurrence,
    SourceContract contract) {
  auto read=ReadConcurrentCreation(file,header,index,method,site,occurrence);
  if(const auto* failure=std::get_if<ConcurrentFailure>(&read))return *failure;
  auto failure=std::get<ConcurrentMetadata>(read).location;
  failure.kind=ConcurrentOutput(contract)==ConcurrentOutputPolicy::kArkDirectiveV1?
      ConcurrentError::kPreparationGate:ConcurrentError::kOutputPolicy;
  return failure;
}
}  // namespace abcd::source
