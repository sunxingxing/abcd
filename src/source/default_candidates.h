// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DEFAULT_CANDIDATES_H_
#define ABCD_SOURCE_DEFAULT_CANDIDATES_H_

#include "parameter_plan.h"

namespace abcd::source {
struct CellPlan;
// A captured formal's original storage protocol. The initial store remains
// in the residual body, where its operand denotes the initialized formal.
struct DefaultCellStorage {
  analysis::OpId initial, test, commit;
};
struct DefaultCandidate {
  std::uint32_t parameter;
  analysis::ValueId entry;
  // Absent for an unused default; its literal may be elided, but a captured
  // read/guard must remain owned by the initializer even without a merge.
  std::optional<analysis::ValueId> merged;
  analysis::ValueOperand fallback;
  analysis::OpId initializer;
  analysis::OpId comparison;
  analysis::OpId branch;
  analysis::WorkBlockId header;
  analysis::WorkBlockId arm;
  analysis::WorkBlockId join;
  analysis::EdgeId present;
  analysis::EdgeId missing;
  analysis::EdgeId merge;
  std::optional<analysis::OpId> undefined;
  std::optional<analysis::OpId> number;
  // Pool identity is verified against the original ValueString, then resolved
  // by TreeConstants in the original method pool. Never executable pool syntax.
  std::optional<abc::PoolIndex> text;
  // A missing-edge initialized-parameter value, with no physical expression op.
  std::optional<analysis::UseId> input;
  std::optional<analysis::WorkBlockId> prologue;
  std::optional<DefaultCellStorage> cell;
  bool IsTest(analysis::OpId op) const {
    return op == comparison || op == branch || op == undefined ||
        (cell && op == cell->test);
  }
  bool IsCellCommit(analysis::OpId op) const { return cell && op == cell->commit; }
};
// A nonliteral boundary, not a migrated default. Captured-cell scope, guard,
// initializer environment and source ownership still need separate proof.
struct CapturedDefaultCandidate {
  DefaultCandidate shape;
  analysis::LexicalAddress address;
  std::optional<analysis::OpId> guard;
};
struct DefaultCandidates {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<DefaultCandidate> values;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::optional<CapturedDefaultCandidate> capture;
};
enum class DefaultCandidateError : std::uint8_t {
  kRevision, kInvalidGraph, kResourceLimit, kWorkLimit
};
// Candidate discovery only, NOT permission to erase CFG/phi or move defaults
// into a signature. Later proof must check entry escapes, initializer scope,
// arguments/length and signature origins. Requires verified simplified normal
// IR. Entry environment allocation/stores may precede the first test; the
// independent proof must retain and validate them. Stops at the first
// non-default prologue; never scans a body looking for
// coincidental undefined tests. No old SourceAst or register identity input.
[[nodiscard]] std::variant<DefaultCandidates, DefaultCandidateError>
FindDefaultCandidates(const analysis::ValueProgram& graph,
    const ParameterPlan& parameters, std::uint32_t length,
    analysis::SemanticBudget budget = {});
[[nodiscard]] std::variant<DefaultCandidates, DefaultCandidateError>
FindParameterExpressionCandidates(const analysis::ValueProgram&,
                                  const ParameterPlan&, std::uint32_t length,
                                  analysis::SemanticBudget budget = {},
                                  const CellPlan* cells = nullptr);
}  // namespace abcd::source
#endif
