#ifndef ABCD_ANALYSIS_COMPLETION_RELATION_INPUTS_H_
#define ABCD_ANALYSIS_COMPLETION_RELATION_INPUTS_H_

#include "abcd/analysis/close_outcome_relation.h"
#include "abcd/analysis/dominators.h"

namespace abcd::analysis {
// Shared by sibling close queries over this immutable method. Raw events are
// lifted from the original body, and catch facts cover every original source.
// The caller accounts for this storage while queries borrow it. Entry/exit,
// SSA transfer, and the outcome worklists remain query-local.
class CompletionRelationInputs {
 public:
  CompletionRelationInputs(const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
      const ExceptionFlow&, const ExceptionSsa&, CompletionReplay,
      std::optional<ExternalExceptionPolicy>, SemanticBudget);

  bool Matches(const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
      const ExceptionFlow&, const ExceptionSsa&, CompletionReplay,
      std::optional<ExternalExceptionPolicy>) const;
  std::span<const RawEventNode> Nodes() const { return raw_.Nodes(); }
  std::span<const CatchPayloadFact> CatchPayloads() const { return catches_; }
  const DominatorTree& EntryDominance() const { return entry_dominance_; }
  std::size_t Bytes() const { return grant_ - arena_.Available(); }
  std::size_t Peak() const { return arena_.Peak(); }
  std::uint64_t Work() const { return arena_.Work(); }

 private:
  const abc::MethodBody& body_;
  abc::ProfileId profile_;
  std::uint64_t frame_;
  const ExceptionFlow& flow_;
  const ExceptionSsa& ssa_;
  CompletionReplay replay_;
  std::optional<ExternalExceptionPolicy> policy_;
  std::size_t grant_;
  RawEventArena arena_;
  RawEventGraph raw_;
  std::pmr::vector<CatchPayloadFact> catches_;
  DominatorTree entry_dominance_;
};

[[nodiscard]] std::variant<CompletionRelation, CompletionRelationFailure> AnalyzeCompletionRelation(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
    const ExceptionFlow&, const ExceptionSsa&, std::span<const CompletionEntry>,
    std::span<const CompletionExit>, CompletionRelationBudget,
    const CompletionRelationInputs*);
}  // namespace abcd::analysis
#endif
