// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_STATEMENT_PROGRAM_H_
#define ABCD_SOURCE_STATEMENT_PROGRAM_H_
#include "tree_checks.h"
#include "abcd/analysis/dominators.h"
#include <array>
namespace abcd::source {
struct StatementProgramId { std::uint32_t value; auto operator<=>(const StatementProgramId&) const = default; };
enum class StatementTransferKind : std::uint8_t { kContinue, kBreak };
struct StatementTransfer {
  StatementTransferKind kind;
  StmtId target;
  bool operator==(const StatementTransfer&) const = default;
};
struct StatementStop {};
using StatementSuccessor = std::variant<StatementStop,StatementProgramId,StatementTransfer>;
enum class StatementProgramKind : std::uint8_t { kBarrier,kTransparent,kExpression,kDecision,kTransfer };
enum class StatementProgramMode : std::uint8_t { kStructuredTransfers, kFunctionTransfers, kForwardLabels };
struct StatementProgramNode {
  StatementProgramKind kind=StatementProgramKind::kBarrier;
  std::optional<StmtId> statement;
  std::array<StatementSuccessor,2> successors;
};
// Acyclic source execution programs stop at their admitted abrupt transfers.
// Forward labels are followed inside this program, and equal terminal
// transfers share an exit. Lexical bindings and handlers remain barriers.
// Synthetic graph nodes carry no source operation or invented phi identity.
struct StatementProgram {
  std::vector<StatementProgramNode> nodes;
  std::vector<StatementProgramId> postorder;
  analysis::DominatorTree dominators;
  // Only the forward-label adapter needs the postdominator and lexical index.
  analysis::DominatorTree postdominators;
  std::vector<std::optional<StmtId>> label_exits;
  std::vector<ScopeId> bound_scopes;
};
[[nodiscard]] StatementProgram BuildStatementProgram(const FunctionTree&, TreeCheckBudget&,
    StatementProgramMode = StatementProgramMode::kStructuredTransfers);
}
#endif
