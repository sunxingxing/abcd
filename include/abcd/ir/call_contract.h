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
  // A possible normal result is independent of termination and of where
  // the transfer sends that result. Only query this for an invocation.
  constexpr bool MayReturnNormally(Completion invocation = Completion::kUnknown) const {
    return PathsFor(invocation).normal && !Proves(CallGuarantee::kNoNormalReturn);
  }
  constexpr bool NoAbruptExit() const {
    return Proves(CallGuarantee::kNoThrow) && Proves(CallGuarantee::kNoFault);
  }
 private:
  std::uint16_t guarantees_ = 0;
};

// A result is scoped to one evaluation of a target set. Only that walk
// can publish its intersection, never a caller-supplied subset of proofs.
class CallAlternatives {
 public:
  constexpr TargetEvidence Evidence() const { return evidence_; }
  constexpr CallContract OnMatch() const {
    return evidence_ == TargetEvidence::kUnresolved ? CallContract{} : common_;
  }
  constexpr CallContract Unconditional() const {
    return evidence_ == TargetEvidence::kExhaustive ? common_ : CallContract{};
  }
 private:
  template<class Target> friend struct CallTargets;
  constexpr CallAlternatives(CallContract common, TargetEvidence evidence)
      : common_(common), evidence_(evidence) {}
  CallContract common_;
  TargetEvidence evidence_;
};
}  // namespace abcd::ir
