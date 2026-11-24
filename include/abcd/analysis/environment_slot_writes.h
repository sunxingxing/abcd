#ifndef ABCD_ANALYSIS_ENVIRONMENT_SLOT_WRITES_H_
#define ABCD_ANALYSIS_ENVIRONMENT_SLOT_WRITES_H_

#include "abcd/analysis/environment_frames.h"

namespace abcd::analysis {
struct EnvironmentCaptureSlot {
  ExceptionNodeId creation;
  CapturedDepth depth;
  LexicalSlot slot;
};
enum class EnvironmentSlotUse { kRead, kCapture };
struct EnvironmentSlotOverwrite {
  ExceptionNodeId phase;
  EnvironmentFrameId frame;
  LexicalSlot slot;
  EnvironmentSlotUse use;
  bool overwritten;
};
struct EnvironmentSlotWrites {
  std::vector<EnvironmentSlotOverwrite> uses;
  std::size_t peak_bytes = 0;
  std::uint64_t work = 0;
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return uses.capacity() * sizeof(EnvironmentSlotOverwrite);
  }
};

// Flow and frames are a verified pair. Recover definite overwrites of exact
// local slots before their raw reads or caller-supplied capture demands.
// A write counts only on its successful Commit.
// A fresh allocation resets all tracked cells of that instance. Entry-relative
// and dynamically selected cells are omitted. This can establish independence
// from a changed initial slot value. A caller must still cover every alias,
// transitive capture, dynamic observation and the values of retained stores.
[[nodiscard]] std::variant<EnvironmentSlotWrites, EnvironmentFrameError>
AnalyzeEnvironmentSlotWrites(const ExceptionFlow&, const EnvironmentFrames&,
    std::span<const EnvironmentCaptureSlot> = {}, SemanticBudget = {});
}  // namespace abcd::analysis
#endif
