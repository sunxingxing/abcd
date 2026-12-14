// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "record_text.h"
#include "abcd/structure/source_details.h"

namespace abcd::structure {
namespace {
const char* Label(abc::AnnotationKind kind) {
  switch (kind) {
    case abc::AnnotationKind::kRuntime: return "runtime";
    case abc::AnnotationKind::kOrdinary: return "ordinary";
    case abc::AnnotationKind::kType: return "type";
    case abc::AnnotationKind::kRuntimeType: return "runtime_type";
  }
  std::terminate();
}
}
void WriteAnnotations(const RecordText& text, const abc::MetadataIndex& index,
                      abc::EntityOffset owner, std::ostream& out) {
  if (!text.details) return;
  const auto& refs = text.details->annotations;
  auto it = std::lower_bound(refs.begin(), refs.end(), owner,
      [](const auto& ref, auto target) { return ref.owner < target; });
  out << ",\"annotations\":[";
  bool comma = false;
  for (; it != refs.end() && it->owner == owner; ++it) {
    if (comma) out << ',';
    comma = true;
    out << "{\"entity\":" << it->item.value << ",\"kind\":\"" << Label(it->kind) << '"';
    const auto parsed = abc::ReadAnnotationItem(text.file, text.header, index, it->item);
    try {
      if (const auto* error = std::get_if<abc::MetadataError>(&parsed))
        throw StructureFailure{it->item, *error};
      const auto& item = std::get<abc::AnnotationItem>(parsed);
      const auto descriptor = text.Read(item.descriptor);
      // Preflight names so a malformed item cannot leave a partial JSON array.
      for (const auto& element : item.elements) text.Read(element.name);
      out << ",\"elements\":" << item.elements.size() << ",\"descriptor\":";
      text.String(out, descriptor);
      out << ",\"members\":[";
      bool separator = false;
      for (const auto& element : item.elements) {
        if (separator) out << ',';
        separator = true;
        out << "{\"name\":";
        text.String(out, element.name);
        out << ",\"tag\":" << static_cast<unsigned>(element.tag)
            << ",\"bits\":" << element.bits << '}';
      }
      out << ']';
    } catch (const StructureFailure& failure) {
      const auto* error = std::get_if<abc::MetadataError>(&failure.error);
      if (!error || *error == abc::MetadataError::kFileChanged || *error == abc::MetadataError::kRead ||
          *error == abc::MetadataError::kResourceLimit) throw;
      out << ",\"metadata_error\":" << static_cast<unsigned>(*error);
    }
    out << '}';
  }
  out << ']';
}
}
