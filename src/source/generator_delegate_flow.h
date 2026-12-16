// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_DELEGATE_FLOW_H_
#define ABCD_SOURCE_GENERATOR_DELEGATE_FLOW_H_

#include "abcd/analysis/completion_relation.h"
#include "generator_delegate.h"
#include "register_copy_facts.h"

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

// Only pure slot copies may disappear from both projection and effect pairing.
inline bool IsScalarTransport(const analysis::ExceptionFlow& original, std::size_t site) {
  using namespace analysis;
  const auto* assignment = std::get_if<ScalarAssignment>(&original.instructions[site].operation);
  const auto* source = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
  return source && assignment->completion == CompletionEffect::kNormal &&
      (std::holds_alternative<abc::RegisterId>(*source) || std::holds_alternative<Accumulator>(*source));
}

// Method-local cache keyed by original SSA value ID, shared by candidate
// delegates. Raw input may have no single integer mode.
enum class DelegateModeFact : std::uint8_t { kUnseen, kUnproved, kReturn, kThrow, kNext, kTrue, kFalse };

enum class DelegateExitKind : std::uint8_t {
  kForwardedReturn, kUnprovedReturn, kThrow, kNormal
};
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
  struct Dispatch { std::size_t branch, successor; };
  std::optional<Dispatch> dispatch;
  // Exact original slots holding the private generator at this physical edge.
  std::vector<analysis::ScalarSlot> state;
  // Raw synchronous exits after crossing this edge, including replacement
  // returns and external throws. A transported operand alone does not seal it.
  std::vector<analysis::CompletionExit> exits;
  [[nodiscard]] DelegateExitKind Classify(const analysis::ExceptionFlow&, analysis::CompletionExit) const;
};
// A dispatch outcome seen on every modeled visit to this branch.
// No conclusion about a source conditional follows from its location.
struct DelegateDecision {
  std::size_t site;
  analysis::ExceptionArcKind selected;
};
[[nodiscard]] bool DelegateCoverageClosed(const analysis::ExceptionFlow&, std::size_t begin,
    std::span<const std::uint8_t> covered, std::span<const DelegateDecision> decisions);

struct DelegateOpenReturns {
  GeneratorDelegate delegate;
  std::optional<DelegateReturnPort> without_method, completed_method;
  // Original instruction indices reached by the inner protocol proof.
  std::vector<std::size_t> members;
  std::vector<DelegateDecision> decisions;
};

// An open return grants no authority to project the delegate. Its cleanup
// must be proved, and the complete projection must still seal all entries,
// exception edges and erased definitions.
using DelegateProofResult = std::variant<GeneratorDelegate, DelegateOpenReturns,
    FunctionEmitError, abc::MetadataError>;

struct DelegateReturnTail {
  abc::CodeOffset settlement, completion;
  std::vector<abc::CodeOffset> members;
  // Require original forwarding to the async wrapper separately. A tail
  // can throw back into the surrounding iterator's already-closed handler.
  std::vector<analysis::CompletionExit> rejections;
};

// Continue a checked async delegate after one independently proved cleanup exit.
// This covers the pending value's optional final await and its settlement.
// Alternate entries, cleanup ownership and erased uses are separate checks.
[[nodiscard]] std::variant<DelegateReturnTail, FunctionEmitError> ProveDelegateReturnTail(
    const abc::MethodBody&, std::size_t begin, std::size_t end, abc::RegisterId state,
    const abc::FrameLayout&, const GeneratorNames&, const analysis::ExceptionFlow&,
    const analysis::ExceptionDispatch&, const analysis::ExceptionSsa&, std::span<DelegateModeFact>,
    const DelegateReturnPort&, analysis::CompletionEdge preserving_exit);

// One original SSA and creation per normalization. The first unresolved
// coroutine read and the retained-use audit share the same origin proof.
struct DelegateOrigins {
  std::size_t creation;
  std::vector<GeneratorOrigin> values;
};

// Checks the delegation protocol over the original semantic
// operations and transfers. Register allocation and placement of copy-only
// edge programs are independent of the protocol.
[[nodiscard]] DelegateProofResult ProveGeneratorDelegateFlow(
    const abc::MethodBody&, std::size_t begin, std::size_t limit,
    abc::RegisterId state, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionFlow&, const analysis::ExceptionDispatch&,
    const analysis::ExceptionSsa&, std::span<DelegateModeFact>,
    analysis::YieldExecution execution = analysis::YieldExecution::kSynchronous,
    DelegateOrigins* origins = nullptr);
}  // namespace abcd::source
#endif
