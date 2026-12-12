// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_DELEGATE_FLOW_H_
#define ABCD_SOURCE_GENERATOR_DELEGATE_FLOW_H_

#include "abcd/analysis/completion_relation.h"
#include "generator_delegate.h"

namespace abcd::source {
// CaptureFlow publishes paired Before and Commit nodes in instruction order.
inline analysis::ExceptionNodeId OriginalNode(const analysis::ExceptionFlow& flow, std::size_t instruction,
                                              analysis::ExceptionPhase phase) {
  constexpr std::size_t phases_per_instruction = 2;
  const auto id = instruction * phases_per_instruction + (phase == analysis::ExceptionPhase::kCommit);
  if (id >= flow.nodes.size() || flow.nodes[id].instruction.value != instruction || flow.nodes[id].phase != phase)
    throw FunctionEmitError::kKind;
  return {static_cast<std::uint32_t>(id)};
}

// Method-local cache keyed by original SSA value ID, shared by candidate
// delegates. Raw input may have no single integer mode.
enum class DelegateModeFact : std::uint8_t { kUnseen, kUnproved, kReturn, kThrow, kNext };

// A source cleanup consumes an original return edge and its pending value.
// The absent-method arm may still owe the final await of that value.
struct DelegateReturnPort {
  struct Use {
    analysis::ExceptionNodeId before;
    analysis::SsaValueId value;
  };
  analysis::CompletionEdge edge;
  abc::CodeOffset entry;
  std::vector<analysis::ScalarSlot> payload;
  bool pending_await = false;
  // Original uses proved to carry this edge's payload. The surrounding
  // completion owner still has to check which exits and effects they own.
  std::vector<Use> transported;
};
struct DelegateOpenReturns {
  abc::CodeOffset continuation;
  std::optional<DelegateReturnPort> without_method, completed_method;
};

// An open return grants no authority to project the delegate. Its cleanup
// must be proved, and the complete projection must still seal all entries,
// exception edges and erased definitions.
using DelegateProofResult = std::variant<GeneratorDelegate, DelegateOpenReturns,
    FunctionEmitError, abc::MetadataError>;

// Checks the delegation protocol over the original semantic
// operations and transfers. Register allocation and placement of copy-only
// edge programs are independent of the protocol.
[[nodiscard]] DelegateProofResult ProveGeneratorDelegateFlow(
    const abc::MethodBody&, std::size_t begin, std::size_t limit,
    abc::RegisterId state, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionFlow&, const analysis::ExceptionDispatch&,
    const analysis::ExceptionSsa&, std::span<DelegateModeFact>, std::size_t bytes,
    analysis::YieldExecution execution = analysis::YieldExecution::kSynchronous);
}  // namespace abcd::source
#endif
