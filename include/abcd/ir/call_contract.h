// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/completion_paths.h"

namespace abcd::ir {
enum class TargetEvidence : std::uint8_t { kUnresolved, kCandidates, kExhaustive };
// Only positive guarantees are stored. Missing bits never authorize
// transformations. In particular a private stack store is still a write.
enum class CallGuarantee : std::uint16_t {
  kReturnConvention = 1,
  kPreservesCallerFrame = 2,
  kNoMemoryRead = 4,
  kNoMemoryWrite = 8,
  kNoThrow = 16,
  kNoFault = 32,
  kNoNormalReturn = 64,
  kTerminates = 128
};

class CallContract {
 public:
  // Identity for a walk over all reachable instructions. Never use this
  // for an unresolved call, an incomplete walk or a pending component.
  static constexpr CallContract EmptyBody() {
    auto facts = FromCompletion(Completion::kImpossible);
    facts.Establish(CallGuarantee::kNoMemoryRead);
    facts.Establish(CallGuarantee::kNoMemoryWrite);
    facts.Establish(CallGuarantee::kTerminates);
    return facts;
  }
  // Proof applies only to the supplied execution domain. Use the full
  // invocation projection, not just target acquisition, for a call.
  static constexpr CallContract FromCompletion(Completion completion) {
    CallContract facts;
    const auto paths = PathsFor(completion);
    if (!paths.language_throw) facts.Establish(CallGuarantee::kNoThrow);
    if (!paths.machine_fault) facts.Establish(CallGuarantee::kNoFault);
    if (!paths.normal) facts.Establish(CallGuarantee::kNoNormalReturn);
    return facts;
  }
  constexpr bool Proves(CallGuarantee fact) const {
    return (guarantees_ & static_cast<std::uint16_t>(fact)) != 0;
  }
  constexpr void Establish(CallGuarantee fact) {
    guarantees_ |= static_cast<std::uint16_t>(fact);
  }
  constexpr void Revoke(CallGuarantee fact) {
    guarantees_ &= ~static_cast<std::uint16_t>(fact);
  }
  constexpr void Intersect(CallContract other) { guarantees_ &= other.guarantees_; }
  constexpr bool Opaque() const { return guarantees_ == 0; }
  constexpr bool NoAbruptExit() const {
    return Proves(CallGuarantee::kNoThrow) && Proves(CallGuarantee::kNoFault);
  }
 private:
  std::uint16_t guarantees_ = 0;
};

// Recompute from the current target evidence, never from a prior join.
// A guarded arm can use its own intersection. The caller cannot rely on
// it outside the guard unless the target set was proved exhaustive.
class CallAlternatives {
 public:
  explicit constexpr CallAlternatives(TargetEvidence evidence) : evidence_(evidence) {}
  constexpr TargetEvidence Evidence() const { return evidence_; }
  constexpr void Include(CallContract target) {
    if (observed_) common_.Intersect(target);
    else common_ = target;
    observed_ = true;
  }
  constexpr CallContract OnMatch() const {
    return evidence_ == TargetEvidence::kUnresolved ? CallContract{} : common_;
  }
  constexpr CallContract Unconditional() const {
    return evidence_ == TargetEvidence::kExhaustive ? common_ : CallContract{};
  }
 private:
  CallContract common_;
  TargetEvidence evidence_;
  bool observed_ = false;
};
}  // namespace abcd::ir
