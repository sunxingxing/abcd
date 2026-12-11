// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_VALUE_FLOW_H_
#define ABCD_ANALYSIS_EXCEPTION_VALUE_FLOW_H_
#include "abcd/analysis/exception_ssa.h"
#include "abcd/analysis/exception_throw_domain.h"
#include "abcd/analysis/register_value_flow.h"

namespace abcd::analysis {
enum class ExceptionThrowRefinement : std::uint8_t { kNone, kGuardedNonHole, kGuardedCatchPayload };
enum class PendingExceptionValues : std::uint8_t { kUnknown, kLanguage };
enum class ExceptionLoadProof : std::uint8_t {
  kLanguage, kCallerGuardedModule, kCatchGuardedModule, kLexicalResetSnapshot,
  kSendableClassSlot, kLexicalCarriedSnapshot, kInitializedSendableReceiver,
  kCallerGuardedSendableSlot, kCatchGuardedSendableSlot, kInitializedSendableSlot
};
struct ExceptionLoadFact {
  // Must name the reachable Commit for the corresponding load operation.
  // kLanguage is an owner-proven normal result, not permission for guard fusion.
  ExceptionNodeId commit;
  // Guarded module facts describe the LOWERED pair, not the raw load
  // (which may return Hole). The owner must emit its certified fused read.
  // A lexical frame snapshot retains Language | Hole on the raw load.
  // Its renewal owner verifies storage and source use separately.
  // A Sendable class slot also retains Hole until its original store commits.
  // The module owner verifies the allocation and every possible slot write.
  ExceptionLoadProof proof = ExceptionLoadProof::kLanguage;
};
struct ExceptionPendingFact {
  // Owner-proven pending payload on this reachable Before site's exception
  // edge, not its normal result. Explicit THROW uses its SSA operand instead.
  ExceptionNodeId before;
  ValueKinds kinds;
};
class ExceptionValueFlow {
 public:
  ExceptionValueFlow(ExceptionValueFlow&&) noexcept = default;
  ExceptionValueFlow& operator=(ExceptionValueFlow&&) noexcept = default;
  // Requires matching immutable flow/SSA. Entry facts are owner premises.
  // Pending exceptions stay unknown absent an explicit owner premise covering
  // runtime/user-code exceptions. Explicit throws retain their SSA categories
  // even under that premise. This is not source admission: operation inputs,
  // captured/module loads and environments still need independent validation.
  // calls is a separate normal-Commit result premise. It changes neither
  // exception payloads nor Before operand validation.
  [[nodiscard]] static std::variant<ExceptionValueFlow, ValueFlowFailure> Build(
      const ExceptionFlow& flow, const ExceptionSsa& ssa,
      std::span<const EntryValueFact> entries, IdfQuota& quota,
      IdfBudget budget = {},
      PendingExceptionValues pending = PendingExceptionValues::kUnknown,
      std::span<const ExceptionLoadFact> loads = {},
      // Per-edge facts override the global pending premise at their sites.
      // Unknown remains the default elsewhere. Owners must cover all possible
      // runtime and user-code sources on each certified edge; opcode names or
      // a NewJSError call alone do not establish that contract.
      std::span<const ExceptionPendingFact> pending_facts = {},
      CallResultValues calls = CallResultValues::kUnknown,
      // Owner premise for frame.thisObj at every LDTHIS, not the ABI slot.
      // Receiver-changing super/resume protocols require separate ownership.
      FrameReceiver receiver = FrameReceiver::kUnknown,
      ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime,
      // Optional fallback, only after ordinary input validation refused. Derive
      // and independently recheck full-CFG edge constraints on explicit throws.
      ExceptionThrowRefinement throws = ExceptionThrowRefinement::kNone,
      GlobalReadValues globals = GlobalReadValues::kUnknown,
      std::shared_ptr<const ExceptionFlow> flow_owner = {},
      std::shared_ptr<const ExceptionSsa> ssa_owner = {});
  [[nodiscard]] std::span<const ValueKinds> Facts() const {
    return {facts_.get(), facts_ ? count_ : 0};
  }
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return Facts().size_bytes() + (guarded_ ? guarded_->AllocatedBytes() : 0);
  }
  const std::shared_ptr<const GuardedCatchEvidence>& GuardedPayloads() const { return guarded_; }
  ValueFlowWork work;
 private:
  ExceptionValueFlow() = default;
  std::unique_ptr<ValueKinds[]> facts_;
  std::size_t count_ = 0;
  std::shared_ptr<const GuardedCatchEvidence> guarded_;
};
}  // namespace abcd::analysis
#endif
