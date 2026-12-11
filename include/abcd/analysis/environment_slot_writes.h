// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ENVIRONMENT_SLOT_WRITES_H_
#define ABCD_ANALYSIS_ENVIRONMENT_SLOT_WRITES_H_

#include "abcd/analysis/environment_frames.h"

namespace abcd::analysis {
struct EnvironmentCaptureSlot {
  ExceptionNodeId creation;
  CapturedDepth depth;
  LexicalSlot slot;
};
struct EnvironmentSlotCheck {
  ExceptionNodeId before;
  CapturedDepth depth;
  LexicalSlot slot;
};
enum class EnvironmentSlotUse { kRead, kCapture, kCheck };
enum class EnvironmentSlotWriter : std::uint8_t { kUnproved, kSelected, kOther, kAllocation };
struct EnvironmentSlotOverwrite {
  ExceptionNodeId phase;
  EnvironmentFrameId frame;
  LexicalSlot slot;
  EnvironmentSlotUse use;
  bool overwritten;
  EnvironmentSlotWriter writer = EnvironmentSlotWriter::kUnproved;
  // Explicit Before queries share installation state for the same physical
  // frame. True means no installation has been attempted since allocation,
  // including on paths that proceeded through a handler.
  bool fresh_private_state = false;
  // Explicit Before checks report the exact successful lexical store when
  // all modeled direct paths select it. Callers still cover aliasing and
  // interprocedural writes.
  std::optional<ExceptionNodeId> unique_write;
};
// A successful creation selected the same physical frame. This identifies
// the last creation on all reaching paths, independently of class-member
// ownership and whether the class already escaped.
struct PrivateNameClassSite {
  ExceptionNodeId installation;
  EnvironmentFrameId frame;
  ExceptionNodeId class_commit;
};
// Both sites are Before phases. The observer may use a retained object after
// the creator frame was popped.
struct PrivateNameInstallCheck {
  ExceptionNodeId installation;
  ExceptionNodeId observer;
};
struct PrivateNameInstalled {
  PrivateNameInstallCheck check;
  EnvironmentFrameId frame;
  ExceptionNodeId commit;
};
struct PrivateNameClassObservation {
  ExceptionNodeId class_commit;
  ExceptionNodeId observer;
  // Optionally observe a slot of the originating class frame after a pop.
  std::optional<LexicalSlot> retained_slot;
};
struct PrivateNameClassInstallation {
  PrivateNameClassObservation observation;
  EnvironmentFrameId frame;
  ExceptionNodeId commit;
  // Exact ordinary write at the observer, stable against this invocation's
  // ordinary stores. Private installations and indirect writes remain the
  // caller's obligations.
  std::optional<ExceptionNodeId> retained_write;
};
struct EnvironmentSlotWrites {
  std::vector<EnvironmentSlotOverwrite> uses;
  std::vector<PrivateNameClassSite> private_classes;
  std::vector<PrivateNameInstalled> private_installed;
  std::vector<PrivateNameClassInstallation> observed_installations;
  std::size_t peak_bytes = 0;
  std::uint64_t work = 0;
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return uses.capacity() * sizeof(EnvironmentSlotOverwrite) +
        private_classes.capacity() * sizeof(PrivateNameClassSite) +
        private_installed.capacity() * sizeof(PrivateNameInstalled) +
        observed_installations.capacity() * sizeof(PrivateNameClassInstallation);
  }
};

// Flow and frames are a verified pair. Recover definite overwrites of exact
// local slots before their raw reads or caller-supplied capture demands.
// A write counts only on its successful Commit.
// A fresh allocation resets all tracked cells of that instance. Entry-relative
// and dynamically selected cells are omitted. This can establish independence
// from a changed initial slot value. A caller must still cover every alias,
// transitive capture, dynamic observation and the values of retained stores.
// With a selected store's Commit, classify whether every reaching write is
// that store or whether all are other stores. Explicit Before checks also
// distinguish only allocation resets from joins of resets and direct writes.
// Checks resolve the slot through the Before frame and share the same SSA as
// regular reads and captures. kAllocation describes resolved direct writers.
// At a private installation Before, the same SSA reports a class candidate
// only for the current frame and a unanimous reaching class Commit.
// Install checks require the same successful raw installation at every
// reaching path, with no intervening attempt or frame allocation. Results
// refer to the installation's physical frame, even after a pop. The caller
// proves the observer refers to the same dynamic class and covers aliasing,
// earlier escapes, and all other observers.
// Class observations select the frame of a known class Commit, before the
// exact installation is known. Match the result with private_classes to
// confirm which class that installation initialized. Both forms use the
// same installation state and the same SSA solve.
[[nodiscard]] std::variant<EnvironmentSlotWrites, EnvironmentFrameError>
AnalyzeEnvironmentSlotWrites(const ExceptionFlow&, const EnvironmentFrames&,
    std::span<const EnvironmentCaptureSlot> = {}, SemanticBudget = {},
    std::optional<ExceptionNodeId> selected_write = {},
    std::span<const EnvironmentSlotCheck> checks = {},
    std::span<const PrivateNameInstallCheck> install_checks = {},
    std::span<const PrivateNameClassObservation> class_observations = {});
}  // namespace abcd::analysis
#endif
