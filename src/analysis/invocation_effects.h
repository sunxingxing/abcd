// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis {
// Only explicit ABC invocation forms carry this contract. Other operations
// (e.g. property reads) may run user code without being invocation sites.
struct InvocationEffects {
  using E = LanguageEffect;
  static constexpr auto user = E::kHeapRead | E::kHeapWrite | E::kUserCode;
  LanguageEffect flags;

  static constexpr InvocationEffects Plain() { return {user}; }
  static constexpr InvocationEffects Expanded() { return {user | E::kAllocation}; }
  static constexpr InvocationEffects Forwarded() { return {user | E::kAllocation | E::kArgumentsRead}; }
  static constexpr InvocationEffects Arguments(CallArgumentForm form) {
    // APPLY acquires the array iterator before argument extraction.
    return form == CallArgumentForm::kApplyArray ? Expanded() : Plain();
  }
  static constexpr InvocationEffects For(const OrdinaryCall&) { return Plain(); }
  static constexpr InvocationEffects For(const ConstructorCall&) { return Plain(); }
  static constexpr InvocationEffects For(const ReceiverCall& op) { return Arguments(op.form); }
  // RuntimeNewObjApply can invoke getters while copying indexed arguments.
  static constexpr InvocationEffects For(const ApplyConstructorCall&) { return Expanded(); }
  // Super construction may throw before the later receiver initialization.
  static constexpr InvocationEffects For(const SuperRange&) { return Expanded(); }
  static constexpr InvocationEffects For(const SuperSpread&) { return Expanded(); }
  static constexpr InvocationEffects For(const SuperForward&) { return Forwarded(); }

  void Apply(SemanticEffects& effects) const {
    effects.normal = effects.before_throw = flags;
    effects.exceptional = ExceptionalCompletion::kMayThrow;
  }
  bool MatchesPhases(const auto& effects) const {
    return effects.normal == flags && effects.before_throw == flags &&
           effects.exceptional == ExceptionalCompletion::kMayThrow &&
           effects.exception_cause == ExceptionCause::kUnclassified;
  }
  bool Matches(const SemanticEffects& effects) const {
    return MatchesPhases(effects) && effects.exception_refinement == ExceptionRefinement::kNone;
  }
};
}  // namespace abcd::analysis
