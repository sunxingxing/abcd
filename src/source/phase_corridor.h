// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASE_CORRIDOR_H_
#define ABCD_SOURCE_PHASE_CORRIDOR_H_

#include "phase_evaluation.h"

#include <limits>
#include <optional>

namespace abcd::source {
struct ExceptionResultStages;
struct EvaluationShape;
class PhaseSnapshotReads;
class TreeCheckBudget;
// Borrow the checked lexical layout for this immutable phased graph. An
// operation without a throw port can still anchor an expression in a try.
class ScopedExceptionLayout {
 public:
  ScopedExceptionLayout(const analysis::ValueProgram&, const analysis::ExceptionRegions*);
  ~ScopedExceptionLayout() { active_ = previous_; }
  ScopedExceptionLayout(const ScopedExceptionLayout&) = delete;
  ScopedExceptionLayout& operator=(const ScopedExceptionLayout&) = delete;
  static const analysis::ExceptionRegions* Find(const analysis::ValueProgram&);
 private:
  inline static thread_local const ScopedExceptionLayout* active_ = nullptr;
  const ScopedExceptionLayout* previous_;
  const analysis::ValueProgram& graph_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  const analysis::ExceptionRegions* layout_;
};
class PhaseBudget {
 public:
  explicit PhaseBudget(analysis::SemanticBudget budget) : initial_(budget), remaining_(budget) {}
  void Step(std::size_t count = 1);
  template<class T> void Array(std::vector<T>& values, std::size_t count) {
    if (count > remaining_.bytes / sizeof(T)) throw EvaluationError::kResourceLimit;
    Step(count); values.resize(count);
    if (values.capacity() > remaining_.bytes / sizeof(T)) throw EvaluationError::kResourceLimit;
    Admit(values.capacity() * sizeof(T));
  }
  analysis::SemanticBudget Remaining() const { return remaining_; }
  void Charge(std::size_t bytes, std::uint64_t work) {
    if (bytes > remaining_.bytes) throw EvaluationError::kResourceLimit;
    Step(work); Admit(bytes);
  }
  std::size_t ActiveBytes() const { return initial_.bytes - remaining_.bytes; }
  // Credit storage after its lifetime ends. Preserve the maximum across
  // sequential proofs because several callers report their admitted peak.
  void Release(std::size_t bytes) {
    if (bytes > ActiveBytes()) throw EvaluationError::kInvalidGraph;
    remaining_.bytes += bytes;
  }
  PhaseEvaluationCost Cost() const {
    return {peak_bytes_, initial_.work - remaining_.work};
  }
  // The caller inherits the historical peak and keeps only live storage.
  void AccountStorage(TreeCheckBudget&) const;
 private:
  void Admit(std::size_t bytes) {
    remaining_.bytes -= bytes;
    const auto active = ActiveBytes();
    if (active > peak_bytes_) peak_bytes_ = active;
  }
  analysis::SemanticBudget initial_, remaining_;
  std::size_t peak_bytes_ = 0;
};
struct PhaseEffectInterval {
  std::size_t count = 0, end = 0;
  bool Append(PhaseEffectInterval next) {
    if (next.count > next.end) return false;
    if (!next.count) return true;
    if (count && end != next.end - next.count) return false;
    count += next.count;
    end = next.end;
    return true;
  }
};
enum class CheckedReadFusion : std::uint8_t { kStandalone, kCompose };
enum class PhaseLiteralIntervals : std::uint8_t { kExclude, kInclude };
// O(B+E+I+V+U+P+S) indexing. Slot comparisons are charged to uniquely consumed
// producers; never perform a fresh graph walk per expression or operand.
// The explicit normal-save overload additionally charges its joint reaching-
// definition proof (including dense facts) and canonical prefix snapshot sort.
class PhaseCorridors {
 public:
  PhaseCorridors(const analysis::ValueProgram& graph, const EvaluationPlan& plan, PhaseBudget& budget,
      PhaseLiteralIntervals literals = PhaseLiteralIntervals::kInclude,
      CheckedReadFusion checked = CheckedReadFusion::kStandalone);
  PhaseCorridors(const analysis::ValueProgram&, const EvaluationPlan&, PhaseBudget&, std::size_t& effect_extent);
  // Explicit normal-save mode. Dispatch remains exact; only independently
  // proven normal-result slots leave the before-throw prefix obligation.
  PhaseCorridors(const analysis::ValueProgram&, const EvaluationPlan&, PhaseBudget&,
      const ExceptionResultStages&, analysis::WorkBlockId entry,
      PhaseLiteralIntervals = PhaseLiteralIntervals::kInclude,
      CheckedReadFusion = CheckedReadFusion::kStandalone);
  bool CanFuse(analysis::OpId producer, analysis::OpId consumer, analysis::UseId use) const;
  // The coordinate-free part of CanFuse: nullopt rejects; true means an
  // invariant pure value needing no corridor; false needs an ordering proof
  // (corridor coordinates here, or the composition order proof).
  [[nodiscard]] std::optional<bool> FuseSemantics(analysis::OpId producer, analysis::OpId consumer,
      analysis::UseId use) const;
  // Explicit saved-value candidate; never grants ordinary multiple-use fusion.
  // The caller must preserve one assignment plus all subsequent binding reads.
  [[nodiscard]] std::optional<bool> SavedSemantics(analysis::OpId, analysis::OpId,
      analysis::UseId, const PhaseSnapshotReads&) const;
  bool SameCatch(analysis::OpId producer, analysis::OpId root,
      ExceptionStageDomain phi_staging = ExceptionStageDomain::kOriginal);
  // The caller independently proves effect order and expression ownership.
  bool PreservesCatchAt(analysis::OpId producer, analysis::OpId anchor);
  // Compare selected dispatch of original throw events, including uncaught exits.
  bool SameDispatch(analysis::OpId producer, analysis::OpId root) const;
  bool HasLocalHandler(analysis::OpId op) const {
    const auto* exit = Exit(op);
    return exit && exit->handler.has_value();
  }
  bool HasCatchCopies(analysis::OpId operation) const;
  // Whether the current expression surface can carry this suspension. The
  // caller still proves its original execution order, uses and dispatch.
  bool EmbeddableSuspension(analysis::OpId operation) const;
  std::optional<analysis::OpId> ModuleGuardRead(analysis::OpId guard) const {
    if (module_peers_.empty() || plan_.operations[guard.value].kind != EvaluationKind::kModuleGuard)
      return {};
    return module_peers_[guard.value];
  }
  std::optional<analysis::OpId> ModuleReadGuard(analysis::OpId read) const {
    if (module_peers_.empty() || !std::holds_alternative<analysis::ValueModuleRead>(graph_.ops[read.value].operation))
      return {};
    return module_peers_[read.value];
  }
  // The op's single result use is owned by a phi (a selection-arm value).
  bool PhiRoot(analysis::OpId operation) const;
  bool NeedsLocalStage(analysis::OpId operation) const {
    return plan_.exception_stage_domain == ExceptionStageDomain::kOriginal && HasCatchCopies(operation);
  }
  // A published group can supply the original throw's snapshot at the
  // expression's entry. The exception-copy verifier checks its full coverage.
  [[nodiscard]] std::optional<analysis::OpId> SharedPrefix(
      analysis::OpId operation, const ExceptionCopyEmission&) const;
  // The value's only canonical (non-receiver, non-identity) occurrence.
  [[nodiscard]] bool SoleUse(analysis::ValueId value, analysis::UseId use) const {
    return UniqueUse(value) == use;
  }
  [[nodiscard]] std::optional<analysis::UseId> UniqueUse(analysis::ValueId value) const {
    return uses_[value.value].Unique();
  }
  std::size_t EffectsBefore(analysis::OpId op) const;
  std::optional<std::size_t> EffectBase(analysis::OpId op) const {
    const auto& position = positions_[graph_.ops[op.value].block.value];
    if (!position.Indexed()) return {};
    return positions_[position.head.value].effect_ordinal;
  }
  bool BeforeInSequence(analysis::OpId producer, analysis::OpId consumer) const;
  // Check original argument-prefix ownership and corridor positions. The
  // caller still verifies effect intervals and the throwing subtree's scope.
  std::optional<analysis::OpId> ArgumentPrefixStart(analysis::OpId call, analysis::UseId input) const;
  bool MatchesArgumentPrefix(analysis::OpId prior, analysis::OpId call, analysis::UseId input,
      std::span<const analysis::OpId> prefixes, std::size_t position) const;
  std::size_t EffectCount(analysis::OpId op) const;
  bool IsEvent(analysis::OpId op) const;
  bool IsEvent(analysis::OpId op, const OpEvaluation& placement) const;
  PhaseEffectInterval Interval(analysis::OpId op) const;
  // A discarded checked read owns the interval through the original guard.
  std::optional<PhaseEffectInterval> CheckedPrefixInterval(analysis::OpId read) const;
  static bool Aggregate(const analysis::ValueOperation& operation);
  static bool Expression(const analysis::ValueOperation& operation);
  // Eligibility for the expanded eager-argument owner. A bound private read
  // or brand check remains ordered and must pass the same corridor checks.
  static bool ArgumentExpression(const analysis::ValueOperation&, const EvaluationShape* = nullptr);
  // A closed language value can be saved in an argument prefix. Its source
  // name and the original reads still require their own scope checks.
  [[nodiscard]] bool ClosedLanguageValue(analysis::OpId) const;
  // A statement or suspension root can own an eager operand expression.
  // This does not authorize moving the root itself; reference/conversion and
  // suspension boundaries remain DescribeEvaluation obligations.
  static bool ConsumesOperands(const analysis::ValueOperation& operation);
  static bool Event(const analysis::ValueOp& op, const OpEvaluation& placement);
 private:
  struct Position {
    static constexpr auto kNoBlock = std::numeric_limits<std::uint32_t>::max();
    analysis::WorkBlockId head{kNoBlock};
    // The head's ordinal is the base for every block in the corridor.
    std::uint32_t effect_ordinal = 0;
    // Both counts are bounded by the number of edges between distinct blocks.
    std::uint32_t order = 0, copies = 0;
    bool Indexed() const { return head.value != kNoBlock; }
  };
  struct CanonicalUse {
    static constexpr auto kMultiple = std::numeric_limits<std::uint32_t>::max();
    void Observe(analysis::UseId use) { occurrence_ = occurrence_ ? kMultiple : use.value + 1; }
    std::optional<analysis::UseId> Unique() const {
      if (!occurrence_ || occurrence_ == kMultiple) return {};
      return analysis::UseId{occurrence_ - 1};
    }
   private:
    std::uint32_t occurrence_ = 0;
  };
  PhaseCorridors(const analysis::ValueProgram&, const EvaluationPlan&, PhaseBudget&,
      PhaseLiteralIntervals, CheckedReadFusion, std::size_t* effect_extent);
  std::optional<bool> FusionSemantics(analysis::OpId, analysis::OpId, analysis::UseId, bool saved) const;
  bool PureLanguageExpression(analysis::OpId, const EvaluationShape&) const;
  const analysis::ValueExceptionalExit* Exit(analysis::OpId) const;
  std::uint32_t ThrowBundle(analysis::OpId op) const { return throws_.empty() ? 0 : throws_[op.value]; }
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& plan_;
  PhaseBudget& budget_;
  CheckedReadFusion checked_;
  std::vector<Position> positions_;
  std::vector<CanonicalUse> uses_;
  // Original exit, nonempty throw bundle and copy IDs are stored one-based.
  std::vector<std::uint32_t> exits_, throws_, staged_;
  std::vector<std::optional<std::uint32_t>> snapshots_;
  std::vector<std::uint32_t> result_prefix_counts_;
  std::vector<std::optional<analysis::OpId>> module_peers_;
  std::vector<std::optional<analysis::OpId>> literal_ends_;
};
}  // namespace abcd::source
#endif
