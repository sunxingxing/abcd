// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_REGION_FAILURE_H_
#define ABCD_SOURCE_EXCEPTION_REGION_FAILURE_H_
#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/exception_regions.h"
#include "abcd/analysis/value_ir.h"
#include <array>
namespace abcd::source {
enum class FrameCloseArrivalKind : std::uint8_t { kCloseFailure, kNonThrowingComparison };
struct FrameCloseArrival {
  abc::CodeOffset pc;
  FrameCloseArrivalKind kind;
  analysis::ExceptionNodeId source;
  std::uint8_t successor;
};
// Measured capacity of the selected creator allocation. Callers check the
// operand against this bound. Unknown ancestor capacity supplies no evidence.
struct FrameSlotRangeEvidence {
  abc::CodeOffset pc;
  abc::EntityOffset creator;
  abc::CodeOffset creation_pc;
  analysis::LexicalSlot slot;
  std::uint16_t slots;
};
// Original declaration alternatives at one ordinary lexical GetValue. A local
// is qualified by its successful physical allocation, independent of how a
// later working-graph projection numbers the environment.
struct FrameReadBinding {
  analysis::LexicalBinding storage;
  std::optional<analysis::ExceptionNodeId> allocation;
  // Capture the selected local before dispatch, while its original unit is
  // in scope. A later successful installation has been ruled out in replay.
  bool capture_at_throw = false;
};
struct FrameReadChoice {
  analysis::ExceptionNodeId observation;
  FrameReadBinding ordinary, alternate;
};
struct FrameReadArrivals {
  std::vector<analysis::EnvironmentFrameEdge> alternatives;
  std::vector<FrameReadChoice> reads;
};
struct FrameWriteAssumption {
  abc::CodeOffset pc;
  analysis::LexicalSlot slot;
  analysis::CapturedDepth ordinary, alternate;
};
struct ConditionalFrameBinding {
  abc::EntityOffset method;
  abc::CodeOffset join;
  std::size_t bindings;
  bool preserve_ancestry;
  std::vector<FrameCloseArrival> arrivals;
  std::optional<FrameReadArrivals> frame_reads;
  bool terminal_scope_exit = false;
  // Recorded approximation, never a physical-frame or complete-source proof.
  // Preserve scalar control/effects while using ordinary lexical declarations.
  std::optional<abc::CodeOffset> ordinary_frame_approximation;
  bool approximation_at_join = false;
  std::optional<FrameSlotRangeEvidence> frame_slot_range;
  std::vector<FrameWriteAssumption> assumed_writes{};
};
// A normal exit is either a real original edge or a nested region summary.
// Continuation is the proven corridor endpoint; target is the raw edge target.
struct ExceptionExitEvidence {
  std::variant<analysis::EdgeId,analysis::TryId> source;
  std::optional<analysis::WorkBlockId> from;
  analysis::WorkBlockId target, continuation;
  std::optional<abc::CodeOffset> pc, working_pc, target_pc, target_working_pc,
      continuation_pc, continuation_working_pc;
  bool operator==(const ExceptionExitEvidence&) const = default;
};
struct ExceptionLayoutEvidence {
  std::optional<abc::CodeOffset> pc;
  abc::CodeOffset working_pc;
  std::optional<analysis::CatchScope> conflicting_scope;
  bool operator==(const ExceptionLayoutEvidence&) const = default;
};
// Original and working boundaries are separate; absent provenance is not PC 0.
struct ExceptionRegionEvidence {
  analysis::TryId region;
  std::optional<abc::CodeOffset> body_pc, handler_pc;
  abc::CodeOffset working_body_pc, working_handler_pc;
  std::optional<std::array<ExceptionExitEvidence,2>> exits;
  std::optional<ExceptionLayoutEvidence> layout;
  bool operator==(const ExceptionRegionEvidence&) const = default;
};
} // namespace abcd::source
#endif
