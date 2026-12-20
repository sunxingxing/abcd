// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_text.h"
#include "abcd/structure/source_details.h"

#include <new>
#include <stdexcept>

#include "../abc/debug_file_changes.h"
#include "abcd/structure/source_identity.h"

namespace abcd::structure {
namespace {
using FileEvidence = SourceIdentityState;
bool Fatal(abc::MetadataError error) {
  return error == abc::MetadataError::kRead ||
         error == abc::MetadataError::kFileChanged ||
         error == abc::MetadataError::kResourceLimit;
}
SourceIdentity Gather(const RecordText& text, const abc::MetadataIndex& index,
                      const abc::RecordInfo& record, SourceDetails* details) {
  if (record.first_method > index.methods.size() ||
      record.method_count > index.methods.size() - record.first_method)
    throw StructureFailure{record.offset, StructureFault::kMemberRange};
  FileEvidence state = FileEvidence::kMissing;
  std::u16string name;
  std::optional<abc::EntityOffset> previous;
  const auto observe = [&](std::optional<abc::EntityOffset> file) {
    if (!file || previous == file) return;
    auto value = text.Read(*file);
    previous = file;
    if (value.empty()) return;
    if (state == FileEvidence::kMissing) {
      name = std::move(value);
      state = FileEvidence::kUnique;
    } else if (value != name) {
      state = FileEvidence::kConflicting;
    }
  };
  try {
    observe(record.source_file);
    std::vector<abc::DebugPosition> retired;
    for (std::size_t i = 0; i < record.method_count; ++i) {
      const auto& method = index.methods[record.first_method + i];
      if (method.owner_offset != record.offset)
        throw StructureFailure{method.offset, StructureFault::kOwner};
      if (!method.debug_info || !method.code) continue;
      const auto decoded = abc::ReadDebugInfo(
          text.file, text.header, *method.debug_info);
      if (const auto* error = std::get_if<abc::MetadataError>(&decoded))
        throw StructureFailure{*method.debug_info, *error};
      const auto& debug = std::get<abc::DebugInfo>(decoded);
      const auto bytes = method.code->instruction_bytes;
      auto scopes = details ? abc::ReadDebugScopes(text.file, text.header, debug, bytes)
                            : abc::detail::ReadFileChanges(text.file, text.header, debug, bytes,
                                                           std::move(retired));
      if (const auto* failure = std::get_if<abc::DebugScopeFailure>(&scopes)) {
        if (const auto* error = std::get_if<abc::MetadataError>(&failure->error))
          throw StructureFailure{failure->offset, *error};
        state = FileEvidence::kIncomplete;
        break;
      }
      auto& positions = std::get<abc::DebugScopes>(scopes);
      // Only filenames are inputs. Never dereference embedded source-code
      // references or open the named files. One method payload stays live.
      for (const auto& position : positions.positions) observe(position.file);
      observe(positions.terminal_file);
      // Inspection has no metadata writer. Reuse this decode for its span map.
      if (!details) retired = std::move(positions.positions);
      else if (!positions.positions.empty())
        details->positions.emplace(method.offset, std::move(positions.positions));
    }
  } catch (const StructureFailure& failure) {
    const auto* error = std::get_if<abc::MetadataError>(&failure.error);
    if (!error || Fatal(*error)) throw;
    state = FileEvidence::kIncomplete;
  }
  return {state, state == FileEvidence::kUnique ? std::move(name) : std::u16string{}};
}
}  // namespace

SourceIdentityResult ReadSourceIdentity(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record, SourceDetails* details) {
  try {
    return Gather(RecordText(file, header), index, record, details);
  } catch (const StructureFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return StructureFailure{record.offset, StructureFault::kResourceLimit};
  } catch (const std::length_error&) {
    return StructureFailure{record.offset, StructureFault::kResourceLimit};
  }
}

void WriteSourceIdentity(const RecordText& text, const abc::MetadataIndex& index,
                         const abc::RecordInfo& record, std::ostream& out) {
  const auto result = ReadSourceIdentity(text.file, text.header, index, record);
  if (const auto* failure = std::get_if<StructureFailure>(&result)) throw *failure;
  const auto& identity = std::get<SourceIdentity>(result);
  out << ",\"source_file_evidence\":{\"state\":" << static_cast<unsigned>(identity.state)
      << ",\"file\":";
  if (identity.state == FileEvidence::kUnique)
    text.String(out, identity.file);
  else
    out << "null";
  out << '}';
}
}  // namespace abcd::structure
