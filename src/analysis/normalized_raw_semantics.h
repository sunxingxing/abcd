// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_NORMALIZED_RAW_SEMANTICS_H_
#define ABCD_ANALYSIS_NORMALIZED_RAW_SEMANTICS_H_
#include "abcd/analysis/completion_relation.h"
#include "capture_flow.h"
#include "numeric_completion.h"
#include "semantic_lifter.h"
namespace abcd::analysis::detail {
// Replay exactly the semantic owner used by ExceptionFlow. This adapter does
// not prove the async protocol; PhasedBody's fresh async owner does that before
// normalization. No allocation, extra query order or resume edge is introduced.
class NormalizedRawSemantics final : public RawEventSemantics {
 public:
  NormalizedRawSemantics(abc::ProfileId profile,std::uint64_t frame,
      std::span<const AwaitSite> awaits,const abc::FrameLayout* layout=nullptr,
      std::span<const YieldSite> yields={}, std::span<const PatternSite> patterns={},
      std::span<const SemanticInstruction> refinements={})
      : lifter_(profile,frame,awaits,layout,yields,patterns,PrivateNameUse::kObserve), refinements_(refinements),
        check_refinements_(!refinements.empty()) {}
  InstructionLift Lift(const abc::BodyInstruction& site) override {
    auto lifted = lifter_.Lift(site);
    if (!check_refinements_) return lifted;
    if (refinements_.empty() || refinements_.front().pc != site.offset)
      throw RawEventFailure{RawEventError::kCorrespondence, site.offset};
    const auto& refined = refinements_.front();
    refinements_ = refinements_.subspan(1);
    const auto proof = refined.effects.exception_refinement;
    if (proof == ExceptionRefinement::kNone) return lifted;
    auto* raw = std::get_if<SemanticInstruction>(&lifted);
    // The phase owner proved which completion is impossible. Replay matches
    // the proof to the original operation and rebuilds enabled successors
    // using the encoded handler and branch target.
    if (!raw || raw->effects.exceptional != ExceptionalCompletion::kMayThrow ||
        !ReplayRefinement(*raw, refined, proof))
      throw RawEventFailure{RawEventError::kCorrespondence, site.offset};
    return lifted;
  }
  bool Complete() const override { return refinements_.empty() && lifter_.Complete(); }

 private:
  static bool ReplayRefinement(SemanticInstruction& raw, const SemanticInstruction& refined,
      ExceptionRefinement proof) {
    switch (proof) {
      case ExceptionRefinement::kNone:
        return false;
      case ExceptionRefinement::kLexicalAllocationResource:
        if (!HasLexicalAllocationResourceFailure(raw) ||
            !std::holds_alternative<PushEnvironment>(refined.operation) ||
            refined.effects.exceptional != ExceptionalCompletion::kImpossible ||
            refined.effects.exception_cause != ExceptionCause::kResourceExhaustion ||
            refined.effects.before_throw != LanguageEffect::kNone) return false;
        ExcludeLexicalAllocationResourceFailure(raw.effects);
        return true;
      case ExceptionRefinement::kInertNumeric: {
        const auto* assignment = std::get_if<ScalarAssignment>(&raw.operation);
        const auto* unary = assignment ? std::get_if<UnaryExpression>(&assignment->expression) : nullptr;
        if (!unary || !InertNumberOperand(unary->op, ValueKinds::NonNaNNumber()) ||
            refined.effects.exceptional != ExceptionalCompletion::kImpossible) return false;
        raw.effects.exceptional = ExceptionalCompletion::kImpossible;
        return true;
      }
      case ExceptionRefinement::kNamedTdz: {
        const auto* guard = std::get_if<HoleGuard>(&raw.operation);
        const auto* terminal = std::get_if<ThrowOperation>(&refined.operation);
        if (!AccumulatorGuard(guard) || !terminal || terminal->kind != ThrowKind::kNamedTdz ||
            terminal->tdz_name != std::get<HoleNameSlot>(guard->name).slot ||
            refined.effects.exceptional != ExceptionalCompletion::kAlwaysThrow) return false;
        raw.effects.exceptional = ExceptionalCompletion::kAlwaysThrow;
        raw.effects.normal_registers = {};
        return true;
      }
    }
    return false;
  }
  SemanticLifter lifter_;
  std::span<const SemanticInstruction> refinements_;
  bool check_refinements_;
};

// Match capture's original coroutine exception edges and saved-frame writes.
// Their register effects are known, but reaching an unprojected VM event is
// still an unknown observable effect in the completion relation.
class CapturedRawSemantics final : public RawEventSemantics, public RawEventExtension {
 public:
  CapturedRawSemantics(const abc::MethodBody& body, abc::ProfileId profile,
      std::uint64_t frame, const abc::FrameLayout* layout)
      : body_(body), frame_(frame), lifter_(profile, frame, {}, layout, {}, {},
          PrivateNameUse::kObserve) {}

  InstructionLift Lift(const abc::BodyInstruction& site) override { return lifter_.Lift(site); }
  bool Complete() const override { return lifter_.Complete(); }

  std::optional<RawEventExtensionEffect> Effect(std::size_t instruction) const override {
    const auto observed = ObserveCoroutine(body_.instructions[instruction], frame_);
    if (!observed) return {};
    return RawEventExtensionEffect{observed->effects.normal_registers,
        observed->effects.exceptional, false, true};
  }

  bool Resume(std::size_t instruction) const override {
    // Connect calls this only on a pinned ISA suspend. Async-generator
    // settlement also saves a frame, with effects owned by ObserveCoroutine.
    return ObserveCoroutine(body_.instructions[instruction], frame_).has_value();
  }

  bool SuspensionIsExit() const override { return false; }

 private:
  const abc::MethodBody& body_;
  std::uint64_t frame_;
  SemanticLifter lifter_;
};

inline void BuildCorrespondingRawEvents(RawEventGraph& raw, abc::ProfileId profile,
    std::uint64_t frame, const ExceptionFlow& flow, CompletionReplay replay,
    const abc::MethodBody& body) {
  const auto dispatch = raw.Select(profile);
  raw.Allocate();
  if (replay == CompletionReplay::kCapture) {
    if (!flow.awaits.empty() || !flow.yields.empty() || !flow.patterns.empty() ||
        flow.has_exception_refinements)
      throw RawEventFailure{RawEventError::kCorrespondence, {}};
    CapturedRawSemantics semantics(body, profile, frame, flow.frame ? &*flow.frame : nullptr);
    raw.Connect(dispatch, profile, frame, &semantics, &semantics);
    return;
  }
  const bool all = replay == CompletionReplay::kAllProtocols;
  const auto refinements = flow.has_exception_refinements
      ? std::span<const SemanticInstruction>{flow.instructions} : std::span<const SemanticInstruction>{};
  // The raw relation needs the encoded private operation's reads, write and
  // throw edge even when it lies outside the query. The source flow binds its
  // identity separately and preserves those effects when it does so.
  NormalizedRawSemantics semantics(profile, frame, flow.awaits,
      flow.frame ? &*flow.frame : nullptr,
      all ? std::span<const YieldSite>{flow.yields} : std::span<const YieldSite>{},
      all ? std::span<const PatternSite>{flow.patterns} : std::span<const PatternSite>{}, refinements);
  raw.Connect(dispatch, profile, frame, nullptr, &semantics);
}
}
#endif
