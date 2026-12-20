// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "parameter_names.h"
#include "../abc/debug_file_changes.h"
#include "../phase_arena.h"

#include <algorithm>
#include <new>
#include <optional>
#include <stdexcept>

#include "abcd/abc/string_entity.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::source {
namespace {
bool Fatal(abc::MetadataError error) {
  return error == abc::MetadataError::kRead ||
         error == abc::MetadataError::kFileChanged ||
         error == abc::MetadataError::kResourceLimit;
}
bool ValidName(std::u16string_view name, std::string_view self_binding,
               ParameterNameDomain domain) {
  switch (domain) {
    case ParameterNameDomain::kLegacyWriter:
      return AllowsGlobalReference(name, {{}, self_binding, {}});
    case ParameterNameDomain::kSourceTree:
      return IsSourceIdentifier(name);
  }
  return false;
}
}  // namespace

std::size_t RecoveredParameters::AllocatedBytes() const {
  std::size_t bytes = names.capacity() * sizeof(std::optional<std::string>);
  for (const auto& name : names)
    if (name) bytes += name->capacity() + 1;
  return bytes;
}

ParameterNameResult RecoverParameterNames(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MethodInfo& method, const abc::FrameLayout& frame,
    const abc::MethodBody& body, std::string_view self_binding, ParameterNameDomain domain,
    abc::DebugScopes* retained) {
  using Error = ParameterNameError;
  try {
    if (retained) *retained = {};
    if (!method.debug_info || !method.code || (!retained && frame.parameters == 0))
      return Error::kUnproven;
    const auto decoded =
        abc::ReadDebugInfo(file, header, *method.debug_info);
    if (const auto* error = std::get_if<abc::MetadataError>(&decoded))
      return Fatal(*error) ? ParameterNameResult{*error}
                           : ParameterNameResult{Error::kUnproven};
    const auto& debug = std::get<abc::DebugInfo>(decoded);
    auto scoped = abc::detail::ReadDebugLocals(
        file, header, debug, method.code->instruction_bytes);
    if (const auto* error = std::get_if<abc::DebugScopeFailure>(&scoped)) {
      if (const auto* metadata = std::get_if<abc::MetadataError>(&error->error))
        return Fatal(*metadata) ? ParameterNameResult{*metadata}
                                : ParameterNameResult{Error::kUnproven};
      return std::get<abc::DebugScopeError>(error->error) ==
                     abc::DebugScopeError::kResourceLimit
                 ? Error::kResourceLimit
                 : Error::kUnproven;
    }
    if (retained) *retained = std::get<abc::DebugScopes>(std::move(scoped));
    const auto& scopes = retained ? *retained : std::get<abc::DebugScopes>(scoped);
    const auto mapped = MapParameterDebugNames(frame, body, scopes,
                                               header.profile, domain);
    if (const auto* error = std::get_if<Error>(&mapped)) return *error;
    const auto& names = std::get<ParameterOffsets>(mapped);
    RecoveredParameters result;
    result.names.reserve(frame.parameters);
    for (const auto entity : names) {
      auto& stored = result.names.emplace_back();
      if (!entity) continue;
      const auto parsed = abc::ReadStringEntity(
          file, header, *entity);
      if (const auto* error = std::get_if<abc::MetadataError>(&parsed)) {
        if (Fatal(*error))
          return *error;
        else if (domain == ParameterNameDomain::kLegacyWriter)
          return Error::kUnproven;
        else
          continue;
      }
      const auto& name = std::get<std::u16string>(parsed);
      if (!ValidName(name, self_binding, domain)) {
        if (domain == ParameterNameDomain::kLegacyWriter)
          return Error::kUnproven;
        continue;
      }
      stored.emplace();
      stored->reserve(name.size());
      for (const auto ch : name) stored->push_back(static_cast<char>(ch));
    }
    PhaseArena scratch;
    std::pmr::vector<std::size_t> order{&scratch};
    order.reserve(result.names.size());
    for (std::size_t i = 0; i < result.names.size(); ++i)
      if (result.names[i]) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
      return *result.names[a] < *result.names[b];
    });
    for (std::size_t first = 0; first < order.size();) {
      auto end = first + 1;
      while (end < order.size() &&
             result.names[order[first]] == result.names[order[end]])
        ++end;
      if (end != first + 1) {
        if (domain == ParameterNameDomain::kLegacyWriter)
          return Error::kUnproven;
        for (auto i = first; i < end; ++i) result.names[order[i]].reset();
      }
      first = end;
    }
    return result;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source
