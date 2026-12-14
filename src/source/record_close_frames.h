// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_CLOSE_FRAMES_H_
#define ABCD_SOURCE_RECORD_CLOSE_FRAMES_H_

#include "close_frame_selection.h"

namespace abcd::source {
struct GlobalScope;
struct RecordPositionOwner;
struct PrintedFunction;

// Only a closed record can rule out writes through sibling or escaped closures.
// Each authorized tree is the same occurrence inspected by the record census.
class RecordCloseFrames {
 public:
  [[nodiscard]] static std::optional<RecordCloseFrames> Prove(
      std::span<const RecordPositionOwner> owners, const GlobalScope& scope);
  [[nodiscard]] const CloseFrameSelection* Find(const FunctionTree& tree) const;
  [[nodiscard]] bool AllEmitted(std::span<const PrintedFunction> fragments) const;
  [[nodiscard]] bool RequiresArkTs() const { return arkts_; }
  [[nodiscard]] std::string_view Marker() const { return marker_; }
  [[nodiscard]] std::string_view Pending() const { return pending_; }
  [[nodiscard]] std::string_view Payload() const { return payload_; }
  [[nodiscard]] std::size_t RetainedBytes() const {
    return methods_.capacity() * sizeof(methods_[0]) + marker_.capacity() + pending_.capacity() + payload_.capacity() + 3;
  }
 private:
  std::vector<const FunctionTree*> methods_;
  std::string marker_, pending_, payload_;
  bool arkts_ = false;
};
}  // namespace abcd::source
#endif  // ABCD_SOURCE_RECORD_CLOSE_FRAMES_H_
