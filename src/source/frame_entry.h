// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FRAME_ENTRY_H_
#define ABCD_SOURCE_FRAME_ENTRY_H_

#include "abcd/abc/method_body.h"
#include "abcd/abc/frame_layout.h"
#include <optional>

namespace abcd::analysis { struct ActivationProof; }
namespace abcd::source {
// V10 record draft only. Keeps the literal store at its original site.
// The caller must disclose the assumption that captured frames are interchangeable.
[[nodiscard]] std::optional<abc::CodeOffset> ProjectInvariantFrame(abc::MethodBody&, std::uint32_t, std::uint64_t);
// First normal allocation on a constant dispatch path. Subsequent
// executions allocate distinct frames. No projection or instruction edits.
struct RepeatedFrameEntry {
  std::size_t prefix_end;
  std::size_t allocation;
  std::uint16_t slots;
};
[[nodiscard]] std::optional<RepeatedFrameEntry> TraceRepeatedFrame(
    const abc::MethodBody&, const abc::FrameLayout&);
struct InitialFrameEntry {
  std::size_t preheader, allocation;
};
// Prove only the first normal entry into an allocation, never later loop
// iterations. The preheader is an unused instruction slot in the straight
// line prefix, outside every branch and handler destination.
[[nodiscard]] std::optional<InitialFrameEntry> FindInitialFrameEntry(
    const abc::MethodBody&, std::uint32_t locals, std::uint64_t frame);
// Local evidence only. The caller must separately exclude nested writes,
// observations of parent frames, and non-ordinary receiver bindings.
[[nodiscard]] std::optional<abc::CodeOffset> ProjectReceiverFrame(
    abc::MethodBody&, const abc::FrameLayout&);
[[nodiscard]] bool ProjectInitialSnapshot(abc::MethodBody&, const abc::FrameLayout&, abc::CodeOffset);
// Conditional working body for the original, matching activation proof.
// The family must still bind each child to its own generation.
[[nodiscard]] bool ProjectDerivedFrame(
    abc::MethodBody&, const abc::FrameLayout&, const analysis::ActivationProof&);
}  // namespace abcd::source
#endif
