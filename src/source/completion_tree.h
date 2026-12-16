// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COMPLETION_TREE_H_
#define ABCD_SOURCE_COMPLETION_TREE_H_

#include "completion_plan.h"
#include "tree_checks.h"
#include "tree_flow.h"

namespace abcd::source {
void BindNotifiedReturns(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const CompletionPlan& plan, TreeFlow& flow, const FunctionTree& tree);
// Reuse checked operation placements, preserving both cleanup occurrences and
// their original SSA identities. No syntax or executable strings are inferred
// by the printer. Unsupported placements retain their expanded source tree.
// Rule: move the already-fixed return/rethrow into the protected body and put
// its original cleanup occurrence in finally. A private per-entry boolean picks
// the exceptional copy. Normal cleanup preserves the pending completion; its
// throw replaces it. No cleanup is moved inside the original catch protection.
// This first projection intentionally does not deduplicate the two SSA trees.
// Inline generator RETURN uses a yield-local flag: NEXT and caught THROW clear
// it, while native RETURN executes its original cleanup under the original
// surrounding protection. No pending RETURN payload is synthesized/read.
void RecoverFinalizers(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
                       const CompletionPlan& plan, const TreeFlow& flow,
                       FunctionTree& tree);

// A sequence projection only: borrows expressions, symbols and statements from
// the real AST. The actual AST is checked first for ownership and lexical
// scope. Restoring the original corridor order lets the existing edge/operand
// checks account for every original operation without storing a second source
// tree.
class CompletionTreeView {
 public:
  CompletionTreeView(const FunctionTree& tree, const CompletionPlan& plan);
  const BlockStmt& Block(StmtId statement) const;
  StmtId Child(std::uint32_t index) const;
  const AnchorPosition& Anchor(AnchorId anchor) const;
  ScopeId TryParent(StmtId statement, ScopeId parent) const;
  // Relocation of this exact original effect into a selected cleanup block.
  // The original-flow verifier still checks its actual exception target.
  bool RetainedProtection(analysis::OpId, ScopeId, std::optional<analysis::CatchScope>) const;
  std::vector<std::optional<ScopeId>> RetainedBoundaries() const;
  void Finish(const analysis::ValueProgram&, const EvaluationPlan&, const ForOfEmissionView*,
      TreeFlow&) const;
  const std::vector<SymbolId>& Symbols() const { return symbols_; }

 private:
  struct Corridor {
    const FinalizerRegion* plan;
    StmtId normal, exceptional, body;
  };
  const FunctionTree& tree_;
  std::vector<BlockStmt> blocks_;
  std::vector<StmtId> children_;
  std::vector<AnchorPosition> anchors_;
  std::vector<std::optional<ScopeId>> parents_;
  std::vector<SymbolId> symbols_;
  std::vector<ExprId> expressions_;
  std::vector<Corridor> corridors_;
  struct SharedCorridor {
    analysis::OpId guard;
    StmtId branch;
    analysis::TryId region;
    StmtId original;
  };
  std::vector<SharedCorridor> shared_;
  struct RetainedCorridor {
    const CompletionPlan::RetainedReturn* plan;
    analysis::TryId owner;
    StmtId original, wrapper, terminal, guard, cleanup;
  };
  std::vector<RetainedCorridor> retained_;
  struct RetainedEffectScope { analysis::OpId operation; ScopeId source; analysis::CatchScope protection; };
  std::vector<RetainedEffectScope> retained_effects_;
  struct YieldCorridor {
    CompletionPlan::YieldReturn plan;
    StmtId yielded, branch;
    std::optional<StmtId> completion;
    std::optional<StmtId> cleanup_arm;
    OriginalYieldThrowRelay throw_relay;
  };
  std::vector<YieldCorridor> yield_routes_;
};
}  // namespace abcd::source
#endif
