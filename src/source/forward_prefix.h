// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FORWARD_PREFIX_H_
#define ABCD_SOURCE_FORWARD_PREFIX_H_
#include "../analysis/value_operation.h"
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
// A normal verified basic block executes its linear prefix before its control
// transfer. Lexical label entry has no operation: emit this same prefix before
// wrappers starting here, without crossing any original operation or edge.
// Callers charge the block's operation count and visit each prefix only once.
inline std::uint32_t ForwardPrefixLength(const analysis::ValueProgram& graph,
                                         analysis::WorkBlockId id) {
  const auto& block=graph.blocks[id.value];
  for(std::uint32_t i=0;i<block.op_count;++i) {
    const auto& op=graph.ops[block.first_op.value+i];
    if(op.life!=analysis::ValueLife::kLive)continue;
    if(analysis::IsValueOperation<analysis::ValueBranch>(op.operation) ||
       analysis::IsValueOperation<analysis::ValueJump>(op.operation) ||
       analysis::IsValueOperation<analysis::ValueReturn>(op.operation) ||
       analysis::IsValueOperation<analysis::ValueThrow>(op.operation))return i;
  }
  return block.op_count;
}
}
#endif
