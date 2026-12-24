// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_NORMAL_FLOW_H_
#define ABCD_ANALYSIS_NORMAL_FLOW_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/method_body.h"
#include "abcd/ir/control_flow.h"

namespace abcd::analysis {

using ir::BlockId;
using ir::FlowEdge;
using ir::FlowEdgeKind;
using ir::kMaxNormalSuccessors;
using FlowBlock = ir::BasicBlock<abc::CodeOffset, abc::ControlTransfer>;

struct NormalFlow {
  std::vector<FlowBlock> blocks;
};

enum class FlowError {
  kEmptyBody,
  kMalformedBody,
  kInvalidTarget,
  kFallthroughPastEnd,
  kResourceLimit,
};

struct FlowFailure {
  FlowError kind;
  abc::CodeOffset offset;
};


using FlowResult = std::variant<NormalFlow, FlowFailure>;

// Owns block/edge storage, not instructions. Exception range boundaries are
// preserved but exception dispatch edges are NOT part of this normal graph.
// A resume edge denotes a possible later activation, not immediate execution.
[[nodiscard]] FlowResult BuildNormalFlow(const abc::MethodBody& body);

}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_NORMAL_FLOW_H_
