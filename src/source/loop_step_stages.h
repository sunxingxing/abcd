#ifndef ABCD_SOURCE_LOOP_STEP_STAGES_H_
#define ABCD_SOURCE_LOOP_STEP_STAGES_H_

#include "exception_copies.h"

namespace abcd::source {
struct LoopStepSlot {
  CatchSlotId slot;
  // A header phi is refreshed on each repeat edge. Otherwise the slot
  // retains the proved entry save for the entire iterator activation.
  std::optional<analysis::ValueId> repeat_value;
  std::uint32_t setup_assignment;
  bool operator==(const LoopStepSlot&) const = default;
};
struct LoopStepEdge {
  std::uint32_t first_slot = 0, count = 0, first_assignment = 0;
  bool operator==(const LoopStepEdge&) const = default;
};
struct LoopStepDemand {
  ThrowCopies placement;
  std::uint32_t slot;
  bool operator==(const LoopStepDemand&) const = default;
};
struct LoopStepStages {
  std::vector<LoopStepEdge> edges;
  std::vector<LoopStepSlot> slots;
  std::vector<LoopStepDemand> demands;
  std::uint32_t assignment_count = 0;
  LoopStepEdge At(analysis::EdgeId edge) const {
    return edges.empty() ? LoopStepEdge{} : edges[edge.value];
  }
  bool operator==(const LoopStepStages&) const = default;
};
}  // namespace abcd::source
#endif
