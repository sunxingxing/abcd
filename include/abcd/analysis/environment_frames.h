#ifndef ABCD_ANALYSIS_ENVIRONMENT_FRAMES_H_
#define ABCD_ANALYSIS_ENVIRONMENT_FRAMES_H_

#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
struct EnvironmentFrameId {
  std::uint32_t value;
  auto operator<=>(const EnvironmentFrameId&) const = default;
};
struct EnvironmentFrameEntry {};
struct EnvironmentFramePush {
  ExceptionNodeId phase;
  EnvironmentFrameId parent;
};
struct EnvironmentFramePop {
  ExceptionNodeId phase;
  EnvironmentFrameId frame;
};
struct EnvironmentFramePhi {
  ExceptionNodeId phase;
  std::uint32_t first_input = 0;
  std::uint32_t input_count = 0;
};
using EnvironmentFrameDefinition = std::variant<EnvironmentFrameEntry,
    EnvironmentFramePush, EnvironmentFramePop, EnvironmentFramePhi>;
struct EnvironmentFrameEdge {
  ExceptionNodeId source;
  std::uint8_t ordinal;
  ExceptionArcKind kind;
};
struct EnvironmentFrameInput {
  std::variant<EnvironmentFrameEntry, EnvironmentFrameEdge> edge;
  EnvironmentFrameId value;
};
enum class EnvironmentFrameError { kInput, kCorrespondence, kResourceLimit, kWorkLimit };

// The current frame is one SSA value, independent of absolute lexical depth.
// Push defines a fresh frame over its input on Commit. Pop selects the actual
// parent of its input. A phi retains each original successor ordinal, including
// a backedge whose frame is selected by another phi. No path unfolding or
// physical allocation-site equivalence is implied. Binding addresses and source
// syntax require separate proofs.
class EnvironmentFrames {
 public:
  EnvironmentFrames(EnvironmentFrames&&) noexcept = default;
  EnvironmentFrames& operator=(EnvironmentFrames&&) noexcept = default;
  [[nodiscard]] static std::variant<EnvironmentFrames, EnvironmentFrameError>
  Build(const ExceptionFlow&, SemanticBudget = {});
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  Verify(const ExceptionFlow&, SemanticBudget = {}) const;

  [[nodiscard]] std::optional<EnvironmentFrameId> Before(ExceptionNodeId phase) const;
  [[nodiscard]] std::optional<EnvironmentFrameId> After(ExceptionNodeId phase) const;
  [[nodiscard]] const EnvironmentFrameDefinition& Definition(EnvironmentFrameId id) const {
    return definitions_[id.value];
  }
  [[nodiscard]] std::span<const EnvironmentFrameInput> Inputs(EnvironmentFrameId) const;
  [[nodiscard]] std::size_t AllocatedBytes() const;

 private:
  EnvironmentFrames() = default;
  using State = std::optional<EnvironmentFrameId>;
  struct Phase {
    State before, after;
  };
  std::vector<Phase> phases_;
  std::vector<EnvironmentFrameDefinition> definitions_;
  std::vector<EnvironmentFrameInput> inputs_;
};
}  // namespace abcd::analysis
#endif
