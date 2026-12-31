// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSURE_FRAME_H_
#define ABCD_SOURCE_CLOSURE_FRAME_H_

#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/environment_frames.h"
#include "abcd/source/capture_preservation.h"

namespace abcd::source {
// The sole observer reached on a changed route must create a closure
// directly over the entry frame instead of the sole local environment.
inline std::optional<analysis::ExceptionNodeId> ShiftedClosureSite(
    std::span<const analysis::EnvironmentFrameObservation> observations,
    const analysis::EnvironmentCaptureTransitions& paths) {
  using namespace analysis;
  if (!paths.exact || paths.sites.size() != observations.size()) return {};
  std::optional<ExceptionNodeId> selected;
  for (std::size_t i = 0; i < observations.size(); ++i) {
    const auto& site = paths.sites[i];
    if (site.phase != observations[i].phase) return {};
    if (!site.after_transition.Witness()) continue;
    const auto* observer = std::get_if<EnvironmentFrameObserver>(&observations[i].operation);
    const auto* before = site.before_transition.Fixed();
    const auto* after = site.after_transition.Fixed();
    if (selected || !observer || *observer != EnvironmentFrameObserver::kCreateFunction ||
        !before || !after || before->locals != 1 || before->outer.value ||
        after->locals || after->outer.value) return {};
    selected = site.phase;
  }
  return selected;
}

// Check the transitive effects of one creation. Only reads in its immediate
// frame can be compared against the physical capacity of the class creator.
inline std::optional<analysis::CapturedSlot> HighestReadOnlySlot(
    const CapturePreservations& facts, abc::CodeOffset pc) {
  if (facts.sites.size() != 1 || facts.sites.front().pc != pc ||
      !facts.sites.front().writes.empty() || !facts.private_accesses.empty() ||
      !facts.private_targets.empty() || !facts.buffered_members.empty()) return {};
  std::optional<analysis::CapturedSlot> highest;
  for (const auto& read : facts.lexical_reads) {
    if (read.creation != pc || read.private_key || read.cell.depth.value) return {};
    if (!highest || highest->slot.value < read.cell.slot.value) highest = read.cell;
  }
  return highest;
}
}  // namespace abcd::source
#endif
