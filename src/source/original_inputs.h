// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ORIGINAL_INPUTS_H_
#define ABCD_SOURCE_ORIGINAL_INPUTS_H_

#include "original_flow.h"
#include "recovery_scratch.h"

#include "../phase_arena.h"
#include <deque>

namespace abcd::source {

// Operand verification emits occurrences in proof order. Stage them without
// relocating the prefix, then publish one compact, stable expression index.
class OriginalInputBuilder {
 public:
  OriginalInputBuilder(OriginalFlow& flow)
      : flow_(flow) {}
  OriginalInputBuilder(const OriginalInputBuilder&) = delete;
  OriginalInputBuilder& operator=(const OriginalInputBuilder&) = delete;

  void Record(const analysis::ValueOperand& operand, const analysis::ValueOperand& resolved,
      ExprId expression, std::optional<analysis::UseId> occurrence);
  void Finish();
  PhaseArena& Scratch() { return scratch_; }

 private:
  OriginalFlow& flow_;

  PhaseArena scratch_;
  std::pmr::vector<OriginalInput> first_{&scratch_};
  std::optional<std::pmr::deque<OriginalInput>> following_;
};

}  // namespace abcd::source

#endif
