// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_COMPLETION_RELATION_INPUTS_H_
#define ABCD_ANALYSIS_COMPLETION_RELATION_INPUTS_H_

#include <memory>

#include "abcd/analysis/close_outcome_relation.h"
#include "abcd/analysis/dominators.h"

namespace abcd::analysis {
// Shared by sibling close queries over this immutable method. Raw events are
// lifted from the original body. Raw-to-flow correspondence, base SSA facts
// and catch facts are independent of query inputs. The caller accounts for
// their storage while each query checks its entry, exit and completion paths.
class CompletionRelationInputs {
 public:
  struct Index;
  CompletionRelationInputs(const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
      const ExceptionFlow&, const ExceptionSsa&, CompletionReplay,
      std::optional<ExternalExceptionPolicy>, SemanticBudget);
  ~CompletionRelationInputs();

  bool Matches(const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
      const ExceptionFlow&, const ExceptionSsa&, CompletionReplay,
      std::optional<ExternalExceptionPolicy>) const;
  std::span<const RawEventNode> Nodes() const { return raw_.Nodes(); }
  std::span<const CatchPayloadFact> CatchPayloads() const { return catches_; }
  const DominatorTree& EntryDominance() const { return entry_dominance_; }
  const Index& Indexed() const { return *index_; }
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
  std::unique_ptr<Index> index_;
};

[[nodiscard]] std::variant<CompletionRelation, CompletionRelationFailure> AnalyzeCompletionRelation(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
    const ExceptionFlow&, const ExceptionSsa&, std::span<const CompletionEntry>,
    std::span<const CompletionExit>, CompletionRelationBudget,
    const CompletionRelationInputs*);

// From each supplied original exception edge, every execution must perform a
// single scope exit and rethrow the identical payload to the caller. Only
// effect-free scalar work and intermediate explicit throws may intervene.
// The caller must independently prove that the frame at entry permits the pop.
[[nodiscard]] std::variant<CompletionRelationCost, CompletionRelationFailure> ProveTerminalScopeExit(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame,
    const ExceptionFlow&, const ExceptionSsa&, std::span<const CompletionEntry>,
    CompletionRelationBudget, const CompletionRelationInputs&);
}  // namespace abcd::analysis
#endif
