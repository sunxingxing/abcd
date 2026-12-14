// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "abcd/structure/source_details.h"
#include "abcd/abc/module_specifier.h"
#include "package_source.h"
#include "record_text.h"

namespace abcd::structure {
std::optional<StructureFailure> WriteDependencies(
    std::ostream& out, const corpus::AbcFile& file, const abc::Header& header,
    abc::EntityOffset owner, const ModuleRequests& requests, bool conditional) {
  try {
    if (!requests.phases.empty() && requests.phases.size() != requests.names.size())
      return StructureFailure{owner, StructureFault::kBindings};
    const RecordText text(file, header);
    out << "{\"entity\":" << owner.value;
    if (conditional) out << ",\"bundle_descriptor_required\":true";
    out << ",\"requests\":[";
    for (std::size_t i = 0; i < requests.names.size(); ++i) {
      if (i) out << ',';
      const auto raw = text.Read(requests.names[i]);
      out << "{\"raw\":";
      text.String(out, raw);
      if (!requests.phases.empty() && requests.phases[i] == abc::ModuleRequestPhase::kLazy)
        out << ",\"lazy\":true";
      const auto path = abc::SourceModuleSpecifier(raw);
      if (path != raw) {
        out << ",\"path\":";
        text.String(out, path);
        const auto package = ModulePackage(path);
        if (!package.empty()) {
          out << ",\"package\":";
          text.String(out, package);
        }
        const auto version = std::u16string_view(raw).substr(raw.rfind(u'&') + 1);
        if (!version.empty()) {
          out << ",\"version\":";
          text.String(out, version);
        }
      }
      out << '}';
    }
    out << "]}";
    if (!out) return StructureFailure{owner, StructureFault::kWrite};
    return {};
  } catch (const StructureFailure& failure) {
    return failure;
  }
}
}
