// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_FRAME_SELECTION_H_
#define ABCD_SOURCE_CLOSE_FRAME_SELECTION_H_
#include "abcd/source/source_tree.h"

namespace abcd::source {
class FilePhasedFunction;
class ClassCreator;
struct ClassCaptureParent;
struct CaptureCells;

struct TreeFlow;
struct RecoveryFlow;
struct NullishSyntax;
struct CellPlan;

enum class CloseFrameIntrinsic : std::uint8_t { kSharedFunction };
struct LiveFrameCell {
  CellId cell;
  SymbolId symbol;
  bool initialized_for_invocation = false;
  bool capture_at_throw = false;
};
struct LiveFrameRead {
  analysis::OpId load;
  ExprId expression;
  std::variant<LiveFrameCell, CloseFrameIntrinsic> alternate;
};
struct LiveFrameSelection {
  // Exit indices belong to this tree's frozen OriginalFlow.
  std::vector<std::uint32_t> exits;
  std::vector<LiveFrameRead> reads;
  bool captures_at_throw = false;
};
struct CloseCreatorValue {
  CapturedSymbol storage;
  analysis::SpecialValue value;
  bool operator==(const CloseCreatorValue&) const = default;
};
struct CloseFrameRead {
  ExprId expression;
  std::variant<CloseCreatorValue, CloseFrameIntrinsic> value;
};
// The method proof is conditional on no descendant writing these creator
// cells. Only the closed record may authorize the corresponding source reads.
struct CloseFrameSelection {
  std::vector<CloseFrameRead> reads;
  std::vector<StmtId> returns;
  std::optional<LiveFrameSelection> live;
  // Used only when the finalized source cannot place the exact frame markers.
  std::shared_ptr<const ConditionalFrameBinding> ordinary_fallback;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return sizeof(*this) + reads.capacity() * sizeof(CloseFrameRead) +
        returns.capacity() * sizeof(StmtId) + (live ? live->exits.capacity() * sizeof(std::uint32_t) +
            live->reads.capacity() * sizeof(LiveFrameRead) : 0) +
        (ordinary_fallback ? sizeof(ConditionalFrameBinding) +
            ordinary_fallback->arrivals.capacity() * sizeof(FrameCloseArrival) : 0);
  }
};
enum class CloseFrameEntry : std::uint8_t { kOrdinary, kSendableClass };
struct UnobservedCloseFrame {};
using CloseFrameSelectionResult = std::variant<std::monostate, UnobservedCloseFrame,
    std::shared_ptr<const CloseFrameSelection>>;
// Establish the marker's lifetime on the frozen source evaluation graph.
struct FrameMarkerPlacement {
  std::vector<StmtId> statements, reset_before, reset_return, transfer_before, transfer_return;
  std::vector<StmtId> reset_after, capture_handlers, reset_predicates;
};
[[nodiscard]] std::optional<FrameMarkerPlacement> PlaceFrameMarkers(
    const FunctionTree&, const RecoveryFlow&, const LiveFrameSelection&, const NullishSyntax&);
[[nodiscard]] bool VerifyTerminalCloseFrame(const ConditionalFrameBinding&,
    const TreeFlow&, analysis::EntryFrameCount);
// Publish the validated ordinary source tree as an explicit assumption when
// exact physical-frame selection remains conditional. No graph is rebuilt.
void PublishOrdinaryFrameApproximation(FunctionTree&);
[[nodiscard]] CloseFrameSelectionResult ProveCloseFrameSelection(
    const FilePhasedFunction&, const FunctionTree&, const TreeFlow&, const CellPlan*,
    ClassCreator, const ClassCaptureParent&, analysis::EntryFrameCount, const CaptureCells*,
    CloseFrameEntry, std::optional<abc::CodeOffset>& entry_access);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_CLOSE_FRAME_SELECTION_H_
