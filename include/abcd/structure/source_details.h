// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_STRUCTURE_SOURCE_DETAILS_H_
#define ABCD_STRUCTURE_SOURCE_DETAILS_H_
#include <algorithm>
#include <map>
#include "abcd/structure/record_writer.h"
#include "abcd/abc/annotation_index.h"
#include "abcd/abc/debug_scopes.h"

namespace abcd::structure {
// Retain only compact references while the record writer validates the module.
// Resolve one request at a time, including repeated or unusually long strings.
struct ModuleRequests {
  explicit ModuleRequests(const abc::ModuleInfo& module)
      : names(module.requests), phases(module.request_phases) {}
  std::vector<abc::EntityOffset> names;
  std::vector<abc::ModuleRequestPhase> phases;
};
std::optional<StructureFailure> WriteDependencies(
    std::ostream&, const corpus::AbcFile&, const abc::Header&, abc::EntityOffset,
    const ModuleRequests&, bool conditional);

// Lifetime is one diagnostic record. Line-program events at equal PCs are
// ordered: the final column/file state applies until the next event.
struct SourceDetails {
  const abc::AnnotationIndex& annotations;
  std::optional<abc::EntityOffset> entry;
  std::map<abc::EntityOffset, std::vector<abc::DebugPosition>> positions;
  std::optional<ModuleRequests> requests;
  const abc::DebugPosition* Original(abc::EntityOffset method, std::uint32_t pc) const {
    auto it = positions.find(method);
    if (it == positions.end()) return nullptr;
    const auto& events = it->second;
    const auto end = std::upper_bound(events.begin(), events.end(), pc,
        [](auto target, const auto& event) { return target < event.pc; });
    return end == events.begin() || !std::prev(end)->line ? nullptr : &*std::prev(end);
  }
};
}
#endif
